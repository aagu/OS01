/*
 * kernel/acpi/acpi_cppc.c — AArch64 read-only uACPI _CPC metadata probe
 * (CPUFREQ-S0, Milestone 2)
 *
 * Maps MADT GICC entries to logical CPUs, walks ACPI0007 devices and legacy
 * Processor objects, evaluates _CPC packages strictly read-only, inspects
 * GAS register address spaces at indices 7/13/14, decodes static min/base/max
 * frequencies via cpufreq_decode_cppc_meta(), and notifies arch_cpufreq_on_acpi_ready().
 *
 * Zero PCC shared-memory reads/writes or doorbell pokes are performed.
 */

#include <acpi/acpi_cppc.h>

#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0) && \
    !defined(UACPI_BAREBONES_MODE) && defined(__aarch64__)

#include <arch/cpufreq.h>
#include <errno.h>
#include <log/log.h>
#include <percpu/percpu.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <uacpi/acpi.h>
#include <uacpi/namespace.h>
#include <uacpi/tables.h>
#include <uacpi/types.h>
#include <uacpi/uacpi.h>
#include <uacpi/utilities.h>

#define CPPC_V2_MIN_ENTRIES 21U
#define CPPC_V3_FREQ_ENTRIES 23U
#define ACPI_GICC_MIN_MPIDR_LEN 76U

struct acpi_cppc_madt_map {
    uint32_t acpi_uid;
    uint32_t cpu_id;
    uint32_t aff24;
    bool     mapped;
};

/* File-scope static tables keep stack frames well under -Wframe-larger-than=512. */
static struct acpi_cppc_madt_map s_madt_map[ACPI_CPPC_MAX_CPUS];
static uint32_t                  s_madt_count;
static struct acpi_cppc_cpu_meta s_cppc_entries[ACPI_CPPC_MAX_CPUS];
static uint32_t                  s_cppc_found;
static bool                      s_available;

static bool parse_u32_base10(const char *s, uint32_t *out)
{
    if (!s || !s[0] || !out)
        return false;
    uint64_t acc = 0ULL;
    for (size_t i = 0; s[i] != '\0'; ++i) {
        char ch = s[i];
        if (ch < '0' || ch > '9')
            return false;
        acc = acc * 10ULL + (uint64_t)(ch - '0');
        if (acc > UINT32_MAX)
            return false;
    }
    *out = (uint32_t)acc;
    return true;
}

static bool lookup_cpu_by_uid(uint32_t uid, uint32_t *out_cpu)
{
    for (uint32_t i = 0; i < s_madt_count; ++i) {
        if (s_madt_map[i].mapped && s_madt_map[i].acpi_uid == uid) {
            *out_cpu = s_madt_map[i].cpu_id;
            return true;
        }
    }
    return false;
}

static bool extract_pkg_u32(const uacpi_object_array *pkg, size_t idx,
                            uint32_t *out)
{
    if (!pkg || idx >= pkg->count || !pkg->objects[idx] || !out)
        return false;
    uacpi_u64 val = 0;
    if (uacpi_object_get_integer(pkg->objects[idx], &val) != UACPI_STATUS_OK)
        return false;
    if (val > UINT32_MAX)
        return false;
    *out = (uint32_t)val;
    return true;
}

static enum cpufreq_cpc_space extract_pkg_gas_space(const uacpi_object_array *pkg,
                                                    size_t idx)
{
    if (!pkg || idx >= pkg->count || !pkg->objects[idx])
        return CPUFREQ_CPC_SPACE_NONE;
    uacpi_data_view view;
    if (uacpi_object_get_buffer(pkg->objects[idx], &view) != UACPI_STATUS_OK)
        return CPUFREQ_CPC_SPACE_NONE;
    return cpufreq_decode_gas_space(view.const_bytes, view.length);
}

static const char *cpc_space_str(uint32_t sp)
{
    switch ((enum cpufreq_cpc_space)sp) {
    case CPUFREQ_CPC_SPACE_SYSMEM: return "sysmem";
    case CPUFREQ_CPC_SPACE_PCC:    return "pcc";
    case CPUFREQ_CPC_SPACE_FFH:    return "ffh";
    case CPUFREQ_CPC_SPACE_OTHER:  return "other";
    case CPUFREQ_CPC_SPACE_NONE:
    default:                       return "none";
    }
}

static void acpi_cppc_eval_cpu(uacpi_namespace_node *node, uint32_t acpi_uid)
{
    uint32_t cpu_id = 0U;
    if (!lookup_cpu_by_uid(acpi_uid, &cpu_id))
        return;
    if (cpu_id >= ACPI_CPPC_MAX_CPUS || s_cppc_entries[cpu_id].valid)
        return;

    uacpi_object *pkg_obj = UACPI_NULL;
    uacpi_status st = uacpi_eval_typed(node, "_CPC", UACPI_NULL,
                                       UACPI_OBJECT_PACKAGE_BIT, &pkg_obj);
    if (st != UACPI_STATUS_OK || !pkg_obj)
        return;

    uacpi_object_array pkg;
    st = uacpi_object_get_package(pkg_obj, &pkg);
    if (st != UACPI_STATUS_OK || pkg.count < CPPC_V2_MIN_ENTRIES) {
        uacpi_object_unref(pkg_obj);
        return;
    }

    struct cpufreq_cppc_raw raw;
    memset(&raw, 0, sizeof(raw));

    /* NumEntries and Revision must be integers.  The performance fields
     * (2..5) may legally be Register buffers instead of integers on some
     * firmware; treat those as 0 rather than discarding the whole CPU. */
    bool ok = extract_pkg_u32(&pkg, 0U, &raw.num_entries) &&
              extract_pkg_u32(&pkg, 1U, &raw.revision);
    (void)extract_pkg_u32(&pkg, 2U, &raw.highest_perf);
    (void)extract_pkg_u32(&pkg, 3U, &raw.nominal_perf);
    (void)extract_pkg_u32(&pkg, 4U, &raw.lowest_nonlinear_perf);
    (void)extract_pkg_u32(&pkg, 5U, &raw.lowest_perf);

    if (!ok || raw.num_entries < CPPC_V2_MIN_ENTRIES || pkg.count < raw.num_entries) {
        uacpi_object_unref(pkg_obj);
        return;
    }

    /* Inspect canonical GAS address spaces at indices 7, 13, 14 (read-only). */
    enum cpufreq_cpc_space sp7  = extract_pkg_gas_space(&pkg, 7U);
    enum cpufreq_cpc_space sp13 = extract_pkg_gas_space(&pkg, 13U);
    enum cpufreq_cpc_space sp14 = extract_pkg_gas_space(&pkg, 14U);

    enum cpufreq_cpc_space cpc_space = CPUFREQ_CPC_SPACE_NONE;
    if (sp7 == CPUFREQ_CPC_SPACE_PCC ||
        sp13 == CPUFREQ_CPC_SPACE_PCC ||
        sp14 == CPUFREQ_CPC_SPACE_PCC) {
        cpc_space = CPUFREQ_CPC_SPACE_PCC;
    } else if (sp7 == CPUFREQ_CPC_SPACE_FFH ||
               sp13 == CPUFREQ_CPC_SPACE_FFH ||
               sp14 == CPUFREQ_CPC_SPACE_FFH) {
        cpc_space = CPUFREQ_CPC_SPACE_FFH;
    } else if (sp7 == CPUFREQ_CPC_SPACE_SYSMEM ||
               sp13 == CPUFREQ_CPC_SPACE_SYSMEM ||
               sp14 == CPUFREQ_CPC_SPACE_SYSMEM) {
        cpc_space = CPUFREQ_CPC_SPACE_SYSMEM;
    } else if (sp7 == CPUFREQ_CPC_SPACE_OTHER ||
               sp13 == CPUFREQ_CPC_SPACE_OTHER ||
               sp14 == CPUFREQ_CPC_SPACE_OTHER) {
        cpc_space = CPUFREQ_CPC_SPACE_OTHER;
    }

    /* Optional CPPC v3 frequency fields at indices 21 (Lowest) and 22 (Nominal). */
    if (raw.num_entries >= CPPC_V3_FREQ_ENTRIES && pkg.count >= CPPC_V3_FREQ_ENTRIES) {
        (void)extract_pkg_u32(&pkg, 21U, &raw.lowest_mhz);
        (void)extract_pkg_u32(&pkg, 22U, &raw.nominal_mhz);
    }

    /* Always release uACPI object before decoding/publishing. */
    uacpi_object_unref(pkg_obj);

    uint32_t min_khz = 0U, base_khz = 0U, max_khz = 0U;
    int rc = cpufreq_decode_cppc_meta(&raw, &min_khz, &base_khz, &max_khz);
    if (rc != 0) {
        log_warn("[cpufreq] acpi_cppc cpu%u uid=%u rev=%u entries=%u decode failed (%d)\n",
                 cpu_id, acpi_uid, raw.revision, raw.num_entries, rc);
        return;
    }

    struct acpi_cppc_cpu_meta *m = &s_cppc_entries[cpu_id];
    m->valid       = true;
    m->cpu_id      = cpu_id;
    m->acpi_uid    = acpi_uid;
    m->revision    = raw.revision;
    m->num_entries = raw.num_entries;
    m->min_khz     = min_khz;
    m->base_khz    = base_khz;
    m->max_khz     = max_khz;
    m->cpc_space   = (uint32_t)cpc_space;
    s_cppc_found++;

    log_info("[cpufreq] acpi_cppc cpu%u uid=%u rev=%u entries=%u space=%s min=%u base=%u max=%u kHz\n",
             cpu_id, acpi_uid, raw.revision, raw.num_entries,
             cpc_space_str(m->cpc_space), min_khz, base_khz, max_khz);
}

static uacpi_iteration_decision acpi_cppc_device_cb(void *user,
                                                    uacpi_namespace_node *node,
                                                    uacpi_u32 depth)
{
    (void)user;
    (void)depth;

    uacpi_id_string *uid_str = UACPI_NULL;
    if (uacpi_eval_uid(node, &uid_str) != UACPI_STATUS_OK || !uid_str)
        return UACPI_ITERATION_DECISION_CONTINUE;

    uint32_t uid = 0U;
    bool ok = parse_u32_base10(uid_str->value, &uid);
    uacpi_free_id_string(uid_str);

    if (ok)
        acpi_cppc_eval_cpu(node, uid);

    return UACPI_ITERATION_DECISION_CONTINUE;
}

static uacpi_iteration_decision acpi_cppc_proc_cb(void *user,
                                                  uacpi_namespace_node *node,
                                                  uacpi_u32 depth)
{
    (void)user;
    (void)depth;

    uacpi_object *obj = UACPI_NULL;
    if (uacpi_eval_simple(node, UACPI_NULL, &obj) != UACPI_STATUS_OK || !obj)
        return UACPI_ITERATION_DECISION_CONTINUE;

    uacpi_processor_info pinfo;
    uacpi_status st = uacpi_object_get_processor_info(obj, &pinfo);
    uacpi_object_unref(obj);

    if (st == UACPI_STATUS_OK)
        acpi_cppc_eval_cpu(node, (uint32_t)pinfo.id);

    return UACPI_ITERATION_DECISION_CONTINUE;
}

static int acpi_cppc_parse_madt(void)
{
    uacpi_table madt_tbl;
    memset(&madt_tbl, 0, sizeof(madt_tbl));

    uacpi_status st = uacpi_table_find_by_signature(ACPI_MADT_SIGNATURE, &madt_tbl);
    if (st != UACPI_STATUS_OK || !madt_tbl.hdr)
        return 0;

    uint32_t madt_len = madt_tbl.hdr->length;
    if (madt_len < sizeof(struct acpi_madt)) {
        (void)uacpi_table_unref(&madt_tbl);
        return -EINVAL;
    }

    const uint8_t *base = (const uint8_t *)madt_tbl.hdr;
    uint32_t cpu_cap = percpu_table_capacity();
    if (cpu_cap > ACPI_CPPC_MAX_CPUS)
        cpu_cap = ACPI_CPPC_MAX_CPUS;

    uint32_t off = (uint32_t)sizeof(struct acpi_madt);
    bool clamped = false;
    int rc = 0;

    while (off + sizeof(struct acpi_entry_hdr) <= madt_len) {
        const struct acpi_entry_hdr *ehdr = (const struct acpi_entry_hdr *)(base + off);
        if (ehdr->length < sizeof(struct acpi_entry_hdr) ||
            ehdr->length > madt_len - off) {
            log_warn("[cpufreq] acpi_cppc: malformed MADT entry at off=%u len=%u\n",
                     off, (unsigned)ehdr->length);
            rc = -EINVAL;
            break;
        }

        if (ehdr->type == ACPI_MADT_ENTRY_TYPE_GICC &&
            ehdr->length >= ACPI_GICC_MIN_MPIDR_LEN) {
            const struct acpi_madt_gicc *gicc = (const struct acpi_madt_gicc *)(base + off);
            uint32_t flags = gicc->flags;
            if (flags & (ACPI_GICC_ENABLED | ACPI_GICC_ONLINE_CAPABLE)) {
                uint64_t mpidr = gicc->mpidr;
                if ((mpidr & 0xFF00000000ULL) != 0ULL) {
                    log_warn("[cpufreq] acpi_cppc: GICC Aff3 non-zero (mpidr=0x%llx); fail-closed\n",
                             (unsigned long long)mpidr);
                    rc = -ENOTSUP;
                    break;
                }

                uint32_t aff24 = (uint32_t)(mpidr & 0x00FFFFFFULL);
                for (uint32_t i = 0; i < s_madt_count; ++i) {
                    if (s_madt_map[i].aff24 == aff24) {
                        log_warn("[cpufreq] acpi_cppc: duplicate GICC aff24=0x%06x; fail-closed\n",
                                 aff24);
                        rc = -EINVAL;
                        break;
                    }
                }
                if (rc != 0)
                    break;

                if (s_madt_count >= ACPI_CPPC_MAX_CPUS) {
                    clamped = true;
                } else {
                    struct acpi_cppc_madt_map *e = &s_madt_map[s_madt_count++];
                    e->acpi_uid = gicc->acpi_id;
                    e->aff24    = aff24;
                    e->mapped   = false;
                    e->cpu_id   = 0U;

                    for (uint32_t c = 0; c < cpu_cap; ++c) {
                        if ((percpu_data[c].arch_processor_id & 0x00FFFFFFU) == aff24) {
                            e->cpu_id = c;
                            e->mapped = true;
                            break;
                        }
                    }
                }
            }
        }

        off += ehdr->length;
    }

    (void)uacpi_table_unref(&madt_tbl);

    if (clamped) {
        log_warn("[cpufreq] acpi_cppc: MADT GICC entries exceeded %u; clamped\n",
                 ACPI_CPPC_MAX_CPUS);
    }
    if (rc != 0) {
        s_madt_count = 0U;
        memset(s_madt_map, 0, sizeof(s_madt_map));
    }
    return rc;
}

int acpi_cppc_probe(void)
{
    memset(s_madt_map, 0, sizeof(s_madt_map));
    memset(s_cppc_entries, 0, sizeof(s_cppc_entries));
    s_madt_count = 0U;
    s_cppc_found = 0U;
    __atomic_store_n(&s_available, false, __ATOMIC_RELEASE);

    if (acpi_cppc_parse_madt() != 0 || s_madt_count == 0U)
        return 0;

    (void)uacpi_find_devices("ACPI0007", acpi_cppc_device_cb, UACPI_NULL);

    uacpi_namespace_node *root = uacpi_namespace_root();
    if (root) {
        (void)uacpi_namespace_for_each_child(
            root,
            acpi_cppc_proc_cb,
            UACPI_NULL,
            UACPI_OBJECT_PROCESSOR_BIT,
            UACPI_MAX_DEPTH_ANY,
            UACPI_NULL);
    }

    if (s_cppc_found == 0U)
        return 0;

    __atomic_store_n(&s_available, true, __ATOMIC_RELEASE);
    log_info("[cpufreq] acpi_cppc: discovered _CPC metadata for %u/%u CPUs\n",
             s_cppc_found, s_madt_count);

    (void)arch_cpufreq_on_acpi_ready();
    return 0;
}

bool acpi_cppc_available(void)
{
    return __atomic_load_n(&s_available, __ATOMIC_ACQUIRE);
}

bool acpi_cppc_get_cpu(uint32_t cpu, struct acpi_cppc_cpu_meta *out)
{
    if (!out || cpu >= ACPI_CPPC_MAX_CPUS)
        return false;
    if (!__atomic_load_n(&s_available, __ATOMIC_ACQUIRE))
        return false;
    if (!s_cppc_entries[cpu].valid)
        return false;
    *out = s_cppc_entries[cpu];
    return true;
}

#endif /* OS01_HAS_AML && !UACPI_BAREBONES_MODE && __aarch64__ */
