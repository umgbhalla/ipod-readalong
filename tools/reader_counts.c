/* Offline NanoEmu profiler for one ARM CPU. See docs/research/G8.md.
 * The public QEMU plugin API supplies instruction addresses. Count the
 * relocated ReadAlong text in halfword slots, plus other guest work in
 * slot zero. Save cumulative host uint64_t counters just before RAWORK.
 * No guest memory or register reads. No instrumentation in the app. */
#include <qemu/qemu-plugin.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
static uint64_t base, size, marker;
static size_t bytes;
static struct qemu_plugin_scoreboard *counts;
static FILE *out;

static void sample(unsigned cpu, void *unused)
{
    (void)unused;
    if (!out) return;
    const void *data = qemu_plugin_scoreboard_find(counts, cpu);
    if (fwrite(data, 1, bytes, out) != bytes || fflush(out)) {
        perror("reader-work.bin");
        fclose(out);
        out = NULL;
    }
}

static void track(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        size_t slot = pc - base < size ? 1 + (pc - base) / 2 : 0;
        if (pc == marker)
            qemu_plugin_register_vcpu_insn_exec_cb(insn, sample, QEMU_PLUGIN_CB_NO_REGS, NULL);
        qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(insn, QEMU_PLUGIN_INLINE_ADD_U64,
            (qemu_plugin_u64){counts, slot * sizeof(uint64_t)}, 1);
    }
}

static void done(qemu_plugin_id_t id, void *unused)
{
    (void)id;
    (void)unused;
    if (out) fclose(out);
    qemu_plugin_scoreboard_free(counts);
}

static uint64_t value(const char *arg, const char *prefix)
{
    size_t n = strlen(prefix);
    if (strncmp(arg, prefix, n)) return 0;
    char *end;
    errno = 0;
    unsigned long long v = strtoull(arg + n, &end, 0);
    return errno || *end || v > UINT32_MAX ? 0 : v;
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info,
                                          int argc, char **argv)
{
    if (argc != 3 || !info->system_emulation || info->system.smp_vcpus != 1) return 1;
    base = value(argv[0], "base=");
    size = value(argv[1], "size=");
    marker = value(argv[2], "marker=");
    if (!base || !size || size > 2 * 1024 * 1024 || marker - base >= size ||
        ((base | marker) & 1)) return 1;
    bytes = sizeof(uint64_t) * (1 + (size + 1) / 2);
    out = fopen("reader-work.bin", "wbx");
    if (!out) { perror("reader-work.bin"); return 1; }
    counts = qemu_plugin_scoreboard_new(bytes);
    qemu_plugin_register_vcpu_tb_trans_cb(id, track);
    qemu_plugin_register_atexit_cb(id, done, NULL);
    return 0;
}
