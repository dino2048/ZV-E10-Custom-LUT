/* Internal C calls interwork with the ARM preload entry points. Keep the
 * LCD worker in Thumb-2 to fit the 64 KiB upload budget. */
#ifdef ZVC_SHARED_CRC
#pragma GCC target("thumb")
#endif
#include "lcd_cal.h"
#include "pack_store.h"
#include "flight_diag.h"

#define CONTROL 0x0441b000u
#define TABLES  0x044b9000u
#define GATES   0x04522000u
#define DIRTY   0x0441bb68u
#define REQUEST 0x0441bb6cu
#define GROUP   0x0441ddd4u
#define INDEX   0x0441fd50u
#define MODE    0x0441fd54u
#define MATRIX  0x044be75cu
#define CURVE   0x044c0eecu

/* Source addresses observed at the two memcpy calls in each default-group
 * TBH case. Matrix A starts 0x2a bytes into the copied matrix block. */
static const uint32_t source[16][2] = {
    {0x044bc9f4, 0x044b93c0}, {0x044bca64, 0x044bfe4a},
    {0x044bcad4, 0x044bff4a}, {0x044bcb44, 0x044c004a},
    {0x044bf364, 0x044b94c2}, {0x044bf3d4, 0x044c014a},
    {0x044bfcfa, 0x044c024a}, {0x044bfd6a, 0x044c034a},
    {0x044bfdda, 0x044c044a}, {0x044c054a, 0x044c07ea},
    {0x044c05ba, 0x044b9726}, {0x044bde9c, 0x044c08ea},
    {0x044c062a, 0x044c09ea}, {0x044c069a, 0x044c0aea},
    {0x044c070a, 0x044c0bea}, {0x044c077a, 0x044c0cea},
};

typedef struct {
    volatile uint8_t *control, *tables, *gates;
} LcdMapping;

static ZvcLcdSettings settings;
static int loaded;
static int observed_level = -1;
#ifndef ZVC_LCD_READONLY
static int patched;
static int brightness_pending, preview_pending;
static unsigned editing, watch_enabled;
static unsigned managed_monitor;

/* Single UI producer. Zero invalidates an in-flight snapshot before changing
 * the atomic bytes. Only the monitor waits, never the UI thread. */
static unsigned preview_seq, serial, preview_start;
static ZvcLcdSettings mailbox;
static unsigned preview_ticket, pulsed, pulse_due; /* apply_lock */
static uint32_t last_preview_ms;
static unsigned ticket(void)
{
    return __atomic_load_n(&preview_seq, __ATOMIC_ACQUIRE);
}

static void notify_preview(unsigned value)
{
    __atomic_store_n(&preview_seq, value, __ATOMIC_RELEASE);
    PACK_CALL(240, &preview_seq, 129, 1); /* FUTEX_WAKE_PRIVATE */
}

static unsigned apply_lock, boot_superseded;
static uint32_t previous_index;
static ZvcLcdTables original_work, previous_output;
static ZvcLcdTables original_source, applied_source;
static int source_owned;
/* LCD_AP: source, rc, generation, active level. Sources are stable log IDs. */
enum ApplySource { COMMIT = 1, LEVEL, PAGE, PREVIEW, CANCEL, BOOT_RESTORE,
                   WATCHDOG, WAKE, ROLLBACK, PREVIEW_REPAIR };
enum { REPEAT_DELAY_MS = 200, REPEAT_POLLS = 4 };
enum RepeatResult { SENT, EARLY, SUPERSEDED, BUSY, FOREIGN_TABLE, BAD_CLOCK,
                    UNCHANGED, WRONG_LEVEL, UNMAPPED };
/* All fields except pending are protected by apply_lock. A publication
 * invalidates any older request, including a worker mapping outside the lock. */
static struct {
    uint32_t generation, pending, deadline, retries;
    unsigned index, selectors, level, enabled, custom, preview_stock, restoring;
    ZvcLcdTables target;
} repeat;

static int monotonic_ms(uint32_t *ms, int round_up)
{
    uint32_t ts[2];
    if (PACK_CALL(263, 1, ts, 0)) /* ARM clock_gettime(CLOCK_MONOTONIC) */
        return 0;
    *ms = ts[0] * 1000u + (ts[1] + (round_up ? 999999u : 0u)) / 1000000u;
    return 1;
}

#ifndef ZVC_LCD_WRITE_TRACE
static uint32_t original_selectors;
#endif
#endif

static volatile uint8_t *map(long fd, uint32_t base, unsigned size, unsigned prot)
{
    register long r0 __asm__("r0") = 0;
    register long r1 __asm__("r1") = size;
    register long r2 __asm__("r2") = prot;
    register long r3 __asm__("r3") = 1; /* MAP_SHARED */
    register long r4 __asm__("r4") = fd;
    register long r5 __asm__("r5") = base >> 12;
    register long r7 __asm__("r7") = 192; /* mmap2 */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    long result = r0;
    return (uint32_t)result >= (uint32_t)-4095 ? 0 : (volatile uint8_t *)result;
}

static void unmap(volatile uint8_t *address, unsigned size)
{
    if (address)
        PACK_CALL(91, address, size, 0);
}

#if defined(ZVC_LCD_READONLY) || defined(ZVC_LCD_WRITE_TRACE)
#define ZVC_LCD_TRACE
/* Keep the last explicit test across an unexpected reboot. Flush each
 * checkpoint before accessing the next region. */
static int checkpoint(long fd, const char *label, const uint32_t *values, unsigned count)
{
    if (fd < 0)
        return 1;
    char line[160];
    unsigned length = 0;
    while (*label)
        line[length++] = *label++;
    for (unsigned i = 0; i < count; ++i) {
        line[length++] = ' ';
        for (int shift = 28; shift >= 0; shift -= 4)
            line[length++] = "0123456789abcdef"[(values[i] >> shift) & 15u];
    }
    line[length++] = '\n';
    return PACK_CALL(4, fd, line, length) == length && PACK_CALL(118, fd, 0, 0) == 0;
}

#define NOTE(fd, label) checkpoint(fd, label, 0, 0)
#define VALUES(fd, label, ...) checkpoint(fd, label, (const uint32_t[]){__VA_ARGS__}, \
                                         sizeof((const uint32_t[]){__VA_ARGS__}) / sizeof(uint32_t))
#else
#define NOTE(fd, label) 1
#define VALUES(fd, label, ...) 1
#endif

/* A mismatched firmware or a mapping that cannot be read never reaches a
 * writable mapping. These are reads of the running image, never flash. */
static int site(long fd, long trace, uint32_t address, uint32_t a, uint32_t b)
{
#ifdef ZVC_LCD_TRACE
    if (!VALUES(trace, "signature map address", address))
        return 0;
#endif
    volatile uint8_t *page = map(fd, address & ~4095u, 4096, 1);
    if (!page) {
#ifdef ZVC_LCD_TRACE
        NOTE(trace, "signature map failed");
#endif
        return 0;
    }
    volatile uint16_t *p = (volatile uint16_t *)(page + (address & 4095u));
#ifdef ZVC_LCD_TRACE
    int ok = 0;
    if (NOTE(trace, "signature read")) {
        uint32_t first = p[0] | ((uint32_t)p[1] << 16);
        uint32_t second = p[2] | ((uint32_t)p[3] << 16);
        ok = VALUES(trace, "signature actual/expected", first, second, a, b) &&
             first == a && second == b;
    }
#else
    int ok = p[0] == (uint16_t)a && p[1] == a >> 16 && p[2] == (uint16_t)b && p[3] == b >> 16;
#endif
    unmap(page, 4096);
    return ok;
}

static int verify_sites(long fd, long trace)
{
    return site(fd, trace, 0x03a5e29a, 0x3c28f890, 0xd1042b01) &&
           site(fd, trace, 0x03a73014, 0x447b4b1d, 0x2b00781b) &&
           site(fd, trace, 0x03a73474, 0xb5304b1c, 0x781b447b) &&
           site(fd, trace, 0x03a8a730, 0x4b06b508, 0x447b6802);
}

#ifndef ZVC_LCD_READONLY
static volatile uint8_t *map_region(long fd, long trace, uint32_t base, unsigned size, unsigned prot)
{
    if (!VALUES(trace, "map base/size/prot", base, size, prot))
        return 0;
    return map(fd, base, size, prot);
}

static int map_controller(LcdMapping *m, long trace)
{
    if (!NOTE(trace, "open devmem RDWR SYNC"))
        return -5;
    long fd = PACK_CALL(5, "/dev/mem", 2 | O_NOFOLLOW | 0x101000, 0);
    if (fd < 0)
        return -19;
    if (verify_sites(fd, trace)) {
        m->control = map_region(fd, trace, CONTROL, 0x5000, 3);
        if (m->control)
            m->tables = map_region(fd, trace, TABLES, 0x9000, 3);
        if (m->tables) {
#ifdef ZVC_LCD_WRITE_TRACE
            m->gates = map_region(fd, trace, GATES, 0x1000, 1);
#else
            m->gates = map_region(fd, trace, GATES, 0x1000, 3);
#endif
        }
    }
    PACK_CALL(6, fd, 0, 0);
    return m->control && m->tables && m->gates ? 0 : -19;
}
#endif

static void read_tables(const LcdMapping *m, uint32_t matrix, uint32_t curve, ZvcLcdTables *out)
{
    volatile uint16_t *a = (volatile uint16_t *)(m->tables + (matrix - TABLES));
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j < 3; ++j)
            out->matrix[i][j] = (int16_t)a[i * 3 + j];
    for (unsigned c = 0; c < 3; ++c) {
        volatile uint16_t *p = (volatile uint16_t *)(m->tables + (curve - TABLES) + 0x50 * c);
        for (unsigned i = 0; i < ZVC_LCD_POINTS; ++i)
            out->curve[c][i] = p[i];
    }
}

#ifndef ZVC_LCD_READONLY
static void write_tables(const LcdMapping *m, uint32_t matrix, uint32_t curve, const ZvcLcdTables *in)
{
    volatile uint16_t *a = (volatile uint16_t *)(m->tables + (matrix - TABLES));
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j < 3; ++j)
            a[i * 3 + j] = (uint16_t)in->matrix[i][j];
    for (unsigned c = 0; c < 3; ++c) {
        volatile uint16_t *p = (volatile uint16_t *)(m->tables + (curve - TABLES) + 0x50 * c);
        for (unsigned i = 0; i < ZVC_LCD_POINTS; ++i)
            p[i] = in->curve[c][i];
    }
}
#endif

static int stock_ready(const ZvcLcdTables *tables)
{
    for (unsigned c = 0; c < 3; ++c)
        if (!tables->matrix[c][c] || tables->curve[c][32] <= tables->curve[c][0] ||
            tables->curve[c][32] > 2047)
            return 0;
    return 1;
}

#ifndef ZVC_LCD_READONLY
static void read_source(const LcdMapping *m, unsigned index, ZvcLcdTables *out)
{
    read_tables(m, source[index][0] + 0x2a, source[index][1], out);
}

static void write_source(const LcdMapping *m, unsigned index, const ZvcLcdTables *in)
{
    write_tables(m, source[index][0] + 0x2a, source[index][1], in);
}

static int source_ready(const ZvcLcdTables *tables)
{
    if (!stock_ready(tables))
        return 0;
    for (unsigned c = 0; c < 3; ++c)
        for (unsigned i = 1; i < ZVC_LCD_POINTS; ++i)
            if (tables->curve[c][i] < tables->curve[c][i - 1])
                return 0;
    return 1;
}

/* Undo only our payload. The display engine can replace a template itself. */
static void restore_source(const LcdMapping *m, unsigned index,
                           const ZvcLcdTables *ours, const ZvcLcdTables *stock)
{
    ZvcLcdTables current;
    read_source(m, index, &current);
    if (zvc_bytes_equal(&current, ours, sizeof(current)))
        write_source(m, index, stock);
}
#endif

static uint32_t read_selectors(const LcdMapping *m)
{
    return ((uint32_t)m->gates[0xf80] << 16) | ((uint32_t)m->gates[0x87c] << 8) |
           m->gates[0xbc2];
}

#ifndef ZVC_LCD_READONLY
static void boot_delay(long seconds, long nanoseconds);

static void wait_dirty_clear(const volatile uint8_t *dirty)
{
    for (unsigned retry = 0; retry < 3 && *dirty; ++retry)
        boot_delay(0, 80000000);
}

#ifndef ZVC_LCD_WRITE_TRACE
static void write_selectors(const LcdMapping *m, uint32_t value)
{
    m->gates[0xf80] = value >> 16;
    m->gates[0x87c] = value >> 8;
    m->gates[0xbc2] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
#endif

static int has_active_profile(const ZvcLcdSettings *config)
{
    if (config->enabled != 1 || config->active >= ZVC_LCD_LEVELS)
        return 0;
    const ZvcLcdProfile *profile = &config->profile[config->active];
    for (unsigned i = 0; i < ZVC_LCD_CONTROLS; ++i)
        if (profile->value[i])
            return 1;
    return 0;
}

static void add_factory_baseline(ZvcLcdTables *output, const ZvcLcdTables *factory)
{
    for (unsigned c = 0; c < 3; ++c) {
        for (unsigned j = 0; j < 3; ++j) {
            int origin = (uint16_t)factory->matrix[c][j] & 2047;
            int delta = (uint16_t)output->matrix[c][j] & 2047;
            int value = (origin ^ 1024) + (delta ^ 1024) - 2048 - (c == j ? 512 : 0);
            output->matrix[c][j] = value < -1024 ? 1024 : value > 1023 ? 1023 : value & 2047;
        }
        unsigned previous = 0;
        for (unsigned i = 0; i < ZVC_LCD_POINTS; ++i) {
            int identity = i == 32 ? 2047 : (int)i * 64;
            int value = factory->curve[c][i] + output->curve[c][i] - identity;
            unsigned bounded = value < (int)previous ? previous : value > 2047 ? 2047u : (unsigned)value;
            output->curve[c][i] = bounded;
            previous = bounded;
        }
    }
}

/* Called under apply_lock. The monitor cannot consume this ticket until
 * the caller has finished updating settings and leaving preview. */
static void arm_repeat(void)
{
    uint32_t now;
    if (!monotonic_ms(&now, 1)) {
        ZVC_FLIGHT("LCD_SKIP", BAD_CLOCK, repeat.generation, 0, repeat.level);
        return;
    }
    repeat.deadline = now + REPEAT_DELAY_MS;
    repeat.retries = REPEAT_POLLS;
    __atomic_store_n(&repeat.pending, repeat.generation, __ATOMIC_RELEASE);
}

static int apply(const ZvcLcdSettings *config, long trace, enum ApplySource reason)
{
    int boot = reason == BOOT_RESTORE || reason == WATCHDOG;
    int preview = reason == PREVIEW || reason == PREVIEW_REPAIR;
    if (config->active >= ZVC_LCD_LEVELS || config->enabled > 1)
        return -22;
    int custom = has_active_profile(config);
    if (!custom && !patched && !(reason == PREVIEW_REPAIR && repeat.preview_stock)) {
        /* A slider may already have restored stock by reaching zero. Keep
         * that verified snapshot dormant until the editor actually exits. */
        if (!preview && repeat.preview_stock && repeat.level == config->active) {
            repeat.enabled = config->enabled;
            if (reason != COMMIT) {
                repeat.preview_stock = 0;
                arm_repeat();
            }
        }
        return NOTE(trace, "no hardware change requested") ? 0 : -5;
    }

    ZvcLcdTables output;
    if (custom) {
        const ZvcLcdProfile *profile = &config->profile[config->active];
        ZvcLcdTables logical;
        if (!NOTE(trace, "render preset/adjustment") || zvc_lcd_render(profile, &logical))
            return -22;
        /* Matrix A stores input columns first, with signed 11-bit Q2.9. */
        for (unsigned i = 0; i < 3; ++i)
            for (unsigned j = 0; j < 3; ++j)
                output.matrix[j][i] = logical.matrix[i][j] & 2047;
        zvc_copy(output.curve, logical.curve, sizeof(output.curve));
        if (!VALUES(trace, "render done MatrixA R/RG lut R16", output.matrix[0][0],
                    output.matrix[1][0], output.curve[0][16]))
            return -5;
    }
    LcdMapping m = {0};
    unsigned idx = 0xFFFFFFFFu;
    uint32_t selectors = 0xFFFFFFFFu;
    int rc = map_controller(&m, trace);
    if (rc)
        goto done;

    volatile uint32_t *group = (volatile uint32_t *)(m.control + (GROUP - CONTROL));
    volatile uint32_t *mode = (volatile uint32_t *)(m.control + (MODE - CONTROL));
    volatile uint32_t *index = (volatile uint32_t *)(m.control + (INDEX - CONTROL));
    volatile uint32_t *request = (volatile uint32_t *)(m.control + (REQUEST - CONTROL));
    volatile uint8_t *dirty = m.control + (DIRTY - CONTROL);
    if ((preview || reason == WAKE) && *dirty) {
        rc = -16; /* Retry on a later tick without sleeping under apply_lock. */
        goto done;
    }
    if (custom && trace < 0 && *dirty)
        boot_delay(0, 16000000); /* Let the preceding dial step drain. */
    if ((!custom || trace >= 0) && *dirty) {
        if (!NOTE(trace, custom ? "apply: wait for previous DIRTY" : "disable: wait for previous DIRTY")) {
            rc = -5;
            goto done;
        }
        wait_dirty_clear(dirty);
    }
    idx = *index;
    unsigned active_slot = *mode;
    selectors = read_selectors(&m);
    if (!VALUES(trace, "control group/mode/index/dirty/slot/selectors/C5", *group,
                active_slot, idx, *dirty, *request, selectors, m.gates[0x1c5])) {
        rc = -5;
        goto done;
    }
#ifdef ZVC_LCD_WRITE_TRACE
    boot = 1;
#endif
    if ((boot && (selectors != 0x010100u || *request)) ||
        (preview && (*request || active_slot || ticket() != preview_ticket ||
                     (patched && selectors != 0x010100u)))) {
        NOTE(trace, "skip: expected stock selectors 01/01/00 and request slot 0");
        rc = -16;
        goto done;
    }

    /* DIRTY dispatch selects slot 0 before reading our payload. Stage only
     * while the native producer is idle and the template selection is known. */
    if (*group || active_slot > 4 || idx >= 16 || (selectors & ~0x010101u) || *dirty) {
        NOTE(trace, "skip: control gate");
        rc = -16;
        goto done;
    }
    /* Slots 1..4 are stock Gamma Display Assist (S-Log/HLG monitor LUTs).
     * Never kick them back to Slot 0 on ANY path (LEVEL, WAKE, WATCHDOG,
     * BOOT_RESTORE, PAGE, etc.); COMMIT still returns 0 so user settings
     * persist and take effect once Gamma Display Assist returns MODE to 0. */
    if (active_slot != 0) {
        if (reason == COMMIT) {
            NOTE(trace, "defer: gamma display assist active on commit");
            rc = 0;
            goto done;
        }
        NOTE(trace, "skip: gamma display assist active");
        rc = -16;
        goto done;
    }
    ZvcLcdTables work, template;
    if (!NOTE(trace, "read Slot0 and selected source template")) {
        rc = -5;
        goto done;
    }
    read_tables(&m, MATRIX, CURVE, &work);
    read_source(&m, idx, &template);
    if ((!patched && !stock_ready(&work)) || !source_ready(&template) ||
        *group || *mode != active_slot || *index != idx || *dirty) {
        NOTE(trace, "skip: table readiness or control changed");
        rc = -16;
        goto done;
    }

    int owned = source_owned && previous_index == idx &&
                zvc_bytes_equal(&template, &applied_source, sizeof(template));
    const ZvcLcdTables *source_factory = owned ? &original_source : &template;
    const int same_work = patched && zvc_bytes_equal(&work, &previous_output, sizeof(work));
    /* The driver may copy our template to Slot 0 and then replace the
     * template alone. Losing template ownership does not make that copy stock. */
    const int reloaded = source_owned && previous_index == idx &&
                         zvc_bytes_equal(&work, &applied_source, sizeof(work));
    const ZvcLcdTables *factory = same_work ? (previous_index == idx ? &original_work : source_factory) :
                                  reloaded ? &original_source : &work;
    /* Never adopt a partially reloaded work buffer. A known combination
     * of factory and patched words can be repaired from our saved original.
     * An unfamiliar source/index must survive two separate monitor samples. */
    if ((preview || reason == CANCEL || preview_pending) && (patched || repeat.preview_stock)) {
        int same_index = idx == previous_index;
        if (same_index && !owned && !zvc_bytes_equal(&template, &original_source, sizeof(template))) {
            int mixed = 0, unknown = 0;
            const uint8_t *v = (const uint8_t *)&template;
            const uint8_t *old = (const uint8_t *)&applied_source;
            const uint8_t *stock = (const uint8_t *)&original_source;
            for (unsigned i = 0; i < sizeof(template); i += 2) {
                if (v[i] == stock[i] && v[i + 1] == stock[i + 1])
                    continue;
                if (v[i] == old[i] && v[i + 1] == old[i + 1])
                    mixed = 1;
                else
                    unknown = 1;
            }
            if (mixed && unknown) {
                rc = -16;
                goto cleanup;
            }
            if (mixed) {
                source_factory = &original_source;
                owned = 1;
            }
        }
        if (preview && (!same_index || (!owned &&
            !zvc_bytes_equal(&template, &original_source, sizeof(template))))) {
            static ZvcLcdTables candidate;
            static unsigned candidate_seq, candidate_index;
            if (reason == PREVIEW || candidate_seq != preview_ticket || candidate_index != idx ||
                !zvc_bytes_equal(&candidate, &template, sizeof(template))) {
                candidate_seq = preview_ticket;
                candidate_index = idx;
                zvc_copy(&candidate, &template, sizeof(template));
                rc = -16;
                goto cleanup;
            }
            candidate_seq = 0;
        }
        factory = same_index ? &original_work : source_factory;
    }
    ZvcLcdTables source_output;
    if (custom) {
        zvc_copy(&source_output, &output, sizeof(output));
        add_factory_baseline(&source_output, source_factory);
        add_factory_baseline(&output, factory);
    }
    const ZvcLcdTables *source_target = custom ? &source_output : source_factory;
    int source_changed = 0;
    const ZvcLcdTables *target = custom ? &output : factory;
#ifndef ZVC_LCD_WRITE_TRACE
    if (!patched)
        original_selectors = selectors;
    const uint32_t target_selectors = custom ? 0x010100u : original_selectors;
#else
    const uint32_t target_selectors = selectors;
#endif
    if (reason == PREVIEW_REPAIR) {
        unsigned diff = (idx != previous_index) |
            (!zvc_bytes_equal(&work, target, sizeof(work)) << 1) |
            (!zvc_bytes_equal(&template, source_target, sizeof(template)) << 2);
        if (!diff && selectors == target_selectors && patched == custom) {
            if (pulse_due && pulsed != preview_ticket && !*dirty && !*group &&
                !*request && !*mode && *index == idx && read_selectors(&m) == selectors &&
                ticket() == preview_ticket) {
                *dirty = 1;
                __asm__ volatile("dsb sy" ::: "memory");
                pulsed = preview_ticket;
                ZVC_FLIGHT("LCD_FIX", preview_ticket, 1, idx, config->active);
            }
            goto cleanup;
        }
        ZVC_FLIGHT("LCD_DIFF", preview_ticket, diff, idx, config->active);
    }
    /* A page redraw is not a wake or a preview cancellation. Only elide
     * the transaction if both complete banks still match the live profile. */
    if (reason == PAGE && custom && owned && same_work && repeat.level == config->active &&
        selectors == target_selectors && !*request &&
        zvc_bytes_equal(&work, target, sizeof(work)) &&
        zvc_bytes_equal(&template, source_target, sizeof(template))) {
        ZVC_FLIGHT("LCD_SKIP", UNCHANGED, repeat.generation, 0, config->active);
        goto cleanup;
    }
    ZvcLcdTables observed;
    if ((preview && (ticket() != preview_ticket || *request || read_selectors(&m) != selectors)) ||
        !VALUES(trace, "write Slot0 MatrixA/LUT", MATRIX, CURVE) ||
        *group || *mode != active_slot || *index != idx || *dirty) {
        rc = -16;
        goto done;
    }
    write_tables(&m, MATRIX, CURVE, target);
    __asm__ volatile("dsb sy" ::: "memory");
    read_tables(&m, MATRIX, CURVE, &observed);
    if (zvc_bytes_equal(&observed, target, sizeof(observed))) {
        if ((custom || owned) && !zvc_bytes_equal(&template, source_target, sizeof(template))) {
            read_source(&m, idx, &observed);
            if (!zvc_bytes_equal(&observed, &template, sizeof(template)) ||
                *group || *mode != active_slot || *index != idx || *dirty)
                goto rollback;
            source_changed = 1;
            write_source(&m, idx, source_target);
            __asm__ volatile("dsb sy" ::: "memory");
            read_source(&m, idx, &observed);
            if (!zvc_bytes_equal(&observed, source_target, sizeof(observed)) ||
                !NOTE(trace, custom ? "current source template synced" : "current source template restored"))
                goto rollback;
        }
        if (!NOTE(trace, "Slot0 readback OK; write DIRTY_SLOT u32=0"))
            goto rollback;
#ifndef ZVC_LCD_WRITE_TRACE
        if (selectors != target_selectors)
            write_selectors(&m, target_selectors);
#endif
        if (read_selectors(&m) == target_selectors && !*group &&
            *mode == active_slot && *index == idx && !*dirty) {
            *request = 0;
            __asm__ volatile("dsb sy" ::: "memory");
#ifdef ZVC_LCD_WRITE_TRACE
            if (!NOTE(trace, "write DIRTY_FLAG u8=1") || *group || *mode != active_slot ||
                *index != idx || *dirty || *request || read_selectors(&m) != selectors)
                goto rollback;
            read_tables(&m, MATRIX, CURVE, &observed);
            if (!zvc_bytes_equal(&observed, target, sizeof(observed)))
                goto rollback;
#endif
            if (preview && (ticket() != preview_ticket || *request || *dirty ||
                            *group || *mode || *index != idx || read_selectors(&m) != target_selectors))
                goto rollback;
            *dirty = 1;
            __asm__ volatile("dsb sy" ::: "memory");
            goto published;
        }
    }
rollback:
#ifdef ZVC_LCD_WRITE_TRACE
    NOTE(trace, "pre-trigger transaction stopped; check Slot0 rollback");
#endif
    if (source_changed)
        restore_source(&m, idx, source_target, &template);
    if (!*group && *mode == active_slot && *index == idx && !*dirty) {
#ifdef ZVC_LCD_WRITE_TRACE
        read_tables(&m, MATRIX, CURVE, &observed);
        if (zvc_bytes_equal(&observed, target, sizeof(observed)))
#endif
        write_tables(&m, MATRIX, CURVE, &work);
    }
#ifndef ZVC_LCD_WRITE_TRACE
    write_selectors(&m, selectors);
#endif
    rc = -5;
    goto done;

published:
    if (preview)
        monotonic_ms(&last_preview_ms, 0);
#ifdef ZVC_LCD_WRITE_TRACE
    VALUES(trace, "DIRTY stored; observed flag/slot/mode", *dirty, *request, *mode);
#endif
    if (source_owned && previous_index != idx)
        restore_source(&m, previous_index, &applied_source, &original_source);
    __atomic_store_n(&repeat.pending, 0, __ATOMIC_RELEASE);
    if (++repeat.generation == 0)
        ++repeat.generation;
    repeat.preview_stock = 0;
    repeat.restoring = reason == CANCEL || (reason == COMMIT && preview_pending);
    repeat.level = config->active;
    source_owned = custom;
    if (custom) {
        if (factory != &original_work)
            zvc_copy(&original_work, factory, sizeof(work));
        if (!owned)
            zvc_copy(&original_source, &template, sizeof(template));
        zvc_copy(&applied_source, &source_output, sizeof(source_output));
        zvc_copy(&previous_output, &output, sizeof(output));
        previous_index = idx;
    }
    __asm__ volatile("dsb sy" ::: "memory");
#ifdef ZVC_LCD_WRITE_TRACE
    /* Observe across native display cycles. An idle flag is only a gate
     * for one repeat, since flag clearing is not a hardware receipt. */
    for (unsigned sample = 0; trace >= 0 && sample < 2; ++sample) {
        boot_delay(0, sample ? 160000000 : 80000000);
        read_tables(&m, MATRIX, CURVE, &observed);
        int matches = zvc_bytes_equal(&observed, target, sizeof(observed));
        if (!VALUES(trace, "settle ms/flag/slot/mode/index/C5/match", sample ? 240 : 80,
                    *dirty, *request, *mode, *index, m.gates[0x1c5], matches))
            break;
        if (!sample && matches && !*dirty && !*request && !*mode && !*group && *index == idx &&
            read_selectors(&m) == target_selectors && NOTE(trace, "settle: repeat DIRTY once") &&
            !*dirty && !*request && !*mode && !*group && *index == idx &&
            read_selectors(&m) == target_selectors) {
            read_tables(&m, MATRIX, CURVE, &observed);
            if (zvc_bytes_equal(&observed, target, sizeof(observed))) {
                *dirty = 1;
                __asm__ volatile("dsb sy" ::: "memory");
                NOTE(trace, "settle: repeated DIRTY stored");
            }
        }
    }
#else
    if (!custom && !preview)
        wait_dirty_clear(dirty);
#endif
    if (!custom && !preview) {
#ifdef ZVC_LCD_WRITE_TRACE
        if (trace < 0)
            wait_dirty_clear(dirty);
#endif
        read_tables(&m, MATRIX, CURVE, &observed);
        if (*dirty || *group || *index != idx || !zvc_bytes_equal(&observed, target, sizeof(observed))) {
            NOTE(trace, "disable pending: keeping the previous switch state");
            rc = -16;
            goto done;
        }
    }
    patched = custom;
    if (reason == PREVIEW_REPAIR)
        ZVC_FLIGHT("LCD_FIX", preview_ticket, 2, idx, config->active);
    if (preview && !custom && previous_index != idx) {
        previous_index = idx;
        zvc_copy(&original_work, target, sizeof(original_work));
        zvc_copy(&original_source, source_target, sizeof(original_source));
    }
    /* An enabled switch can still select the factory table at a neutral
     * brightness profile. Keep switch state separate from table ownership. */
    if (!preview || !custom) {
        repeat.custom = custom;
        repeat.preview_stock = preview;
        repeat.index = idx;
        repeat.selectors = target_selectors;
        repeat.enabled = config->enabled;
        zvc_copy(&repeat.target, target, sizeof(repeat.target));
        if (!preview && reason != COMMIT)
            arm_repeat();
    }

done:
    ZVC_FLIGHT("LCD_AP", reason, rc, repeat.generation, config->active);
cleanup:
    unmap(m.gates, 0x1000);
    unmap(m.tables, 0x9000);
    unmap(m.control, 0x5000);
    return rc;
}
#else
static volatile uint8_t *probe_map(long fd, long trace, uint32_t base, unsigned size)
{
    if (!VALUES(trace, "readonly map base/size", base, size))
        return 0;
    volatile uint8_t *page = map(fd, base, size, 1);
    if (!page)
        NOTE(trace, "readonly map failed");
    return page;
}

static int probe_controller(const ZvcLcdSettings *next)
{
    long trace = PACK_CALL(5, "/setting/zvc/lcd_diag.log", 1 | 0x40 | 0x200 | O_NOFOLLOW, 0600);
    if (trace < 0)
        return -5;
    int rc = -5;
    long fd = -1;
    LcdMapping m = {0};
    if (!VALUES(trace, "readonly LCD start enabled/level", next->enabled, next->active) ||
        zvc_sync_directory(ZVC_SETTINGS))
        goto done;
    fd = PACK_CALL(5, "/dev/mem", O_NOFOLLOW, 0);
    if (!VALUES(trace, "readonly devmem fd/errno", fd) || fd < 0)
        goto done;
    if (!verify_sites(fd, trace)) {
        NOTE(trace, "signature verification stopped");
        goto done;
    }
    m.control = probe_map(fd, trace, CONTROL, 0x5000);
    if (!m.control || !NOTE(trace, "read control group/mode/index/dirty/slot"))
        goto done;
    unsigned group = *(volatile uint32_t *)(m.control + (GROUP - CONTROL));
    unsigned mode = *(volatile uint32_t *)(m.control + (MODE - CONTROL));
    unsigned index = *(volatile uint32_t *)(m.control + (INDEX - CONTROL));
    unsigned dirty = m.control[DIRTY - CONTROL];
    unsigned slot = *(volatile uint32_t *)(m.control + (REQUEST - CONTROL));
    if (!VALUES(trace, "control group/mode/index/dirty/slot", group, mode, index, dirty, slot))
        goto done;
    m.gates = probe_map(fd, trace, GATES, 0x1000);
    if (!m.gates || !NOTE(trace, "read selector bytes"))
        goto done;
    uint32_t selectors = read_selectors(&m);
    if (!VALUES(trace, "CALIB_EN/SUB_EN/MTXA_OVR/045221C5", selectors >> 16,
                (selectors >> 8) & 255u, selectors & 255u, m.gates[0x1c5]))
        goto done;
    if (group || mode > 4 || index >= 16 || dirty || (selectors & ~0x010101u)) {
        if (NOTE(trace, "production control gate would skip tables"))
            rc = 0;
        goto done;
    }
    m.tables = probe_map(fd, trace, TABLES, 0x9000);
    ZvcLcdTables work, template;
    if (!m.tables || !NOTE(trace, "read slot0 MatrixA/LUT"))
        goto done;
    read_tables(&m, MATRIX, CURVE, &work);
    if (!VALUES(trace, "slot0 ready/matrixR/LUT R0/R32", stock_ready(&work),
                (uint16_t)work.matrix[0][0], work.curve[0][0], work.curve[0][32]) ||
        !VALUES(trace, "read template MatrixA/LUT", source[index][0] + 0x2a, source[index][1]))
        goto done;
    read_tables(&m, source[index][0] + 0x2a, source[index][1], &template);
    if (VALUES(trace, "template ready/matrixR/LUT R0/R32", stock_ready(&template),
               (uint16_t)template.matrix[0][0], template.curve[0][0], template.curve[0][32]))
        rc = 0;

done:
    if (!rc && !NOTE(trace, "readonly cleanup"))
        rc = -5;
    unmap(m.gates, 0x1000);
    unmap(m.tables, 0x9000);
    unmap(m.control, 0x5000);
    if (fd >= 0)
        PACK_CALL(6, fd, 0, 0);
    if (!rc && !NOTE(trace, "readonly complete"))
        rc = -5;
    PACK_CALL(6, trace, 0, 0);
    return rc;
}
#endif

const ZvcLcdSettings *zvc_lcd_settings(void)
{
    if (!loaded) {
        zvc_lcd_load_file(&settings);
        loaded = 1;
#ifndef ZVC_LCD_READONLY
        __atomic_store_n(&watch_enabled, settings.enabled, __ATOMIC_RELEASE);
#endif
    }
    return &settings;
}

unsigned zvc_lcd_current_level(void)
{
    int level = __atomic_load_n(&observed_level, __ATOMIC_ACQUIRE);
    return level < 0 ? zvc_lcd_settings()->active : (unsigned)level;
}

void zvc_lcd_stop_preview(void)
{
#ifndef ZVC_LCD_READONLY
    if (ticket())
        notify_preview(0);
#endif
}

void zvc_lcd_set_editing(int active)
{
#ifndef ZVC_LCD_READONLY
    zvc_lcd_stop_preview();
    __atomic_store_n(&editing, active, __ATOMIC_RELEASE);
#endif
}

#ifndef ZVC_LCD_READONLY
static int try_apply_lock(void)
{
    return __atomic_exchange_n(&apply_lock, 1, __ATOMIC_ACQUIRE) == 0;
}

static void release_apply_lock(void)
{
    __atomic_store_n(&apply_lock, 0, __ATOMIC_RELEASE);
}

static int apply_current(const ZvcLcdSettings *saved, long trace, enum ApplySource reason)
{
    ZvcLcdSettings next;
    zvc_copy(&next, saved, sizeof(next));
    next.active = zvc_lcd_current_level();
    return apply(&next, trace, reason);
}

static void boot_delay(long seconds, long nanoseconds)
{
    const long delay[2] = {seconds, nanoseconds};
    PACK_CALL(162, delay, 0, 0);
}

#ifdef ZVC_LCD_WRITE_TRACE
static long open_trace(const char *path)
{
    long trace = PACK_CALL(5, path, 1 | 0x40 | 0x200 | O_NOFOLLOW, 0600);
    if (trace >= 0 && zvc_sync_directory(ZVC_SETTINGS)) {
        PACK_CALL(6, trace, 0, 0);
        return -5;
    }
    return trace;
}
#endif

static void monitor_values(const char *stage, const uint32_t *values, unsigned count)
{
#ifdef ZVC_LCD_WRITE_TRACE
    static unsigned writing;
    static int created;
    unsigned idle = 0;
    if (!__atomic_compare_exchange_n(&writing, &idle, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    const char *path = "/setting/zvc/lcd_monitor.log";
    long fd = created ? PACK_CALL(5, path, 1 | 0x40 | 0x400 | O_NOFOLLOW, 0600) : open_trace(path);
    if (fd >= 0) {
        created = checkpoint(fd, stage, values, count);
        PACK_CALL(6, fd, 0, 0);
    }
    __atomic_store_n(&writing, 0, __ATOMIC_RELEASE);
#endif
}

void zvc_lcd_monitor_note(const char *stage, int detail)
{
    const uint32_t value = detail;
    monitor_values(stage, &value, 1);
}

int zvc_lcd_wants_boot_restore(void)
{
    return has_active_profile(zvc_lcd_settings());
}

static int wait_lcd_boot(const volatile uint32_t *ready)
{
    for (unsigned i = 0; __atomic_load_n(ready, __ATOMIC_ACQUIRE) != 1; ++i) {
        if (i == 120)
            return 0;
        boot_delay(0, 250000000);
    }
    /* Activation and panel initialization can finish on different threads. */
    boot_delay(1, 500000000);
    return 1;
}

static void restore_lcd_at_boot(void)
{
    if (__atomic_load_n(&managed_monitor, __ATOMIC_ACQUIRE))
        return;
    long trace = -1;
#ifdef ZVC_LCD_WRITE_TRACE
    trace = open_trace("/setting/zvc/lcd_boot_restore.log");
    if (trace < 0)
        return;
    NOTE(trace, "boot: saved brightness; panel watchdog independent of UI");
#endif
    int rc = -16;
    int published = 0;
    for (unsigned attempt = 1; attempt <= 8; ++attempt) {
        if (__atomic_load_n(&managed_monitor, __ATOMIC_ACQUIRE))
            break;
        if (try_apply_lock()) {
            if (boot_superseded || !zvc_lcd_wants_boot_restore()) {
                NOTE(trace, "boot restore superseded or profile inactive");
                release_apply_lock();
                break;
            }
            if (!VALUES(trace, "boot restore attempt/enabled/level", attempt, settings.enabled, zvc_lcd_current_level())) {
                release_apply_lock();
                break;
            }
            rc = apply_current(&settings, trace, BOOT_RESTORE);
            release_apply_lock();
            if (!VALUES(trace, "boot restore result", rc))
                break;
            if (!rc && published < 2 && attempt < 8) {
                boot_delay(published++ ? 8 : 4, 0);
                continue;
            }
            if (rc != -16 && rc != -19)
                break;
        }
        if (attempt < 8)
            boot_delay(0, 500000000);
    }
#ifdef ZVC_LCD_WRITE_TRACE
    PACK_CALL(6, trace, 0, 0);
#endif
}

/* Observe the same gated banks as apply(), with read-only mappings. A
 * reloaded copy of our current source template is also a valid Slot 0. */
static int panel_overwritten(void)
{
    if (!patched)
        return 1;
    long fd = PACK_CALL(5, "/dev/mem", O_NOFOLLOW, 0);
    if (fd < 0)
        return 0;
    LcdMapping m = {0};
    if (verify_sites(fd, -1)) {
        m.control = map(fd, CONTROL, 0x5000, 1);
        m.tables = map(fd, TABLES, 0x9000, 1);
        m.gates = map(fd, GATES, 0x1000, 1);
    }
    PACK_CALL(6, fd, 0, 0);
    int changed = 0;
    if (m.control && m.tables && m.gates && read_selectors(&m) == 0x010100u) {
        volatile uint32_t *group = (volatile uint32_t *)(m.control + (GROUP - CONTROL));
        volatile uint32_t *mode = (volatile uint32_t *)(m.control + (MODE - CONTROL));
        volatile uint32_t *index = (volatile uint32_t *)(m.control + (INDEX - CONTROL));
        volatile uint32_t *request = (volatile uint32_t *)(m.control + (REQUEST - CONTROL));
        volatile uint8_t *dirty = m.control + (DIRTY - CONTROL);
        unsigned idx = *index;
        if (!*group && !*mode && !*request && !*dirty && idx < 16) {
            ZvcLcdTables work, template;
            read_tables(&m, MATRIX, CURVE, &work);
            read_source(&m, idx, &template);
            changed = stock_ready(&work) && source_ready(&template) &&
                !*group && !*mode && !*request && !*dirty && *index == idx &&
                (idx != previous_index ||
                 !zvc_bytes_equal(&template, &applied_source, sizeof(template)) ||
                 (!zvc_bytes_equal(&work, &previous_output, sizeof(work)) &&
                  !zvc_bytes_equal(&work, &applied_source, sizeof(work))));
        }
    }
    unmap(m.gates, 0x1000);
    unmap(m.tables, 0x9000);
    unmap(m.control, 0x5000);
    return changed;
}

static unsigned sleep_seen;
static unsigned wake_refresh;

void zvc_lcd_note_view_open(uint32_t view_id)
{
    if (view_id == 0xA0u) {
        __atomic_store_n(&sleep_seen, 1, __ATOMIC_RELEASE);
    } else if (__atomic_exchange_n(&sleep_seen, 0, __ATOMIC_ACQ_REL)) {
        /* Auto display sleep (0xA0) resets panel registers while DDR tables
         * stay intact; schedule an immediate refresh plus one 0.5s follow-up. */
        if (__atomic_load_n(&watch_enabled, __ATOMIC_ACQUIRE))
            __atomic_store_n(&wake_refresh, 2, __ATOMIC_RELEASE);
    }
}

static int repeat_idle(const LcdMapping *m)
{
    return !*(volatile uint32_t *)(m->control + (GROUP - CONTROL)) &&
           !*(volatile uint32_t *)(m->control + (MODE - CONTROL)) &&
           !*(volatile uint32_t *)(m->control + (REQUEST - CONTROL)) &&
           !m->control[DIRTY - CONTROL] &&
           *(volatile uint32_t *)(m->control + (INDEX - CONTROL)) == repeat.index &&
           read_selectors(m) == repeat.selectors;
}

/* Recheck the ticket after mapping. Never consume a newer request. */
static unsigned pulse_if_current(const LcdMapping *m, unsigned ticket, int mapped, int level)
{
    if (ticket != __atomic_load_n(&repeat.pending, __ATOMIC_RELAXED))
        return SUPERSEDED;
    /* Editing may start while the monitor maps the controller. Defer,
     * don't discard; publishing a preview invalidates the ticket itself. */
    if (__atomic_load_n(&editing, __ATOMIC_ACQUIRE) || preview_pending ||
        (repeat.custom && __atomic_load_n(&wake_refresh, __ATOMIC_ACQUIRE)))
        return BUSY;
    unsigned result = SUPERSEDED;
    if (settings.enabled == repeat.enabled && patched == repeat.custom &&
        source_owned == patched) {
        if ((unsigned)level >= ZVC_LCD_LEVELS ||
            (repeat.restoring && (unsigned)level != repeat.level))
            result = BUSY; /* A transient model query failure is retryable. */
        else if ((unsigned)level != repeat.level || zvc_lcd_current_level() != repeat.level)
            result = WRONG_LEVEL;
        else if (!mapped)
            result = UNMAPPED;
        else if (!repeat_idle(m))
            result = BUSY;
        else {
            ZvcLcdTables work;
            read_tables(m, MATRIX, CURVE, &work);
            if (!zvc_bytes_equal(&work, &repeat.target, sizeof(work)))
                result = FOREIGN_TABLE;
            else if (!repeat_idle(m))
                result = BUSY;
            else {
                m->control[DIRTY - CONTROL] = 1;
                __asm__ volatile("dsb sy" ::: "memory");
                result = SENT;
            }
        }
    }
    if ((result != BUSY && result != UNMAPPED) || !--repeat.retries)
        __atomic_store_n(&repeat.pending, 0, __ATOMIC_RELEASE);
    return result;
}

static void repeat_steady(int (*read_level)(void))
{
    unsigned ticket = __atomic_load_n(&repeat.pending, __ATOMIC_ACQUIRE);
    if (!ticket || __atomic_load_n(&editing, __ATOMIC_ACQUIRE))
        return;
    uint32_t now;
    if (!monotonic_ms(&now, 0) || !try_apply_lock())
        return;
    uint32_t deadline = repeat.deadline;
    int current = ticket == __atomic_load_n(&repeat.pending, __ATOMIC_RELAXED);
    release_apply_lock();
    if (!current)
        return;
    uint32_t elapsed = now - deadline + REPEAT_DELAY_MS;
    if (elapsed == 0xffffffffu) /* Same fractional millisecond as the commit. */
        elapsed = 0;
    if ((int32_t)(now - deadline) < 0) {
        ZVC_FLIGHT("LCD_SKIP", EARLY, ticket, elapsed, 0);
        return;
    }
    int level = read_level();
    /* A native backlight restore can finish after CANCEL. Reconcile an
     * overwritten custom bank before the normal guarded repeat. */
    if (!try_apply_lock())
        return;
    if (repeat.restoring && repeat.custom && (unsigned)level == repeat.level &&
        ticket == __atomic_load_n(&repeat.pending, __ATOMIC_RELAXED) &&
        !__atomic_load_n(&editing, __ATOMIC_ACQUIRE) && !preview_pending &&
        settings.enabled == repeat.enabled && zvc_lcd_current_level() == repeat.level &&
        panel_overwritten()) {
        if (!apply_current(&settings, -1, CANCEL))
            repeat.restoring = 0;
        else if (!--repeat.retries)
            __atomic_store_n(&repeat.pending, 0, __ATOMIC_RELEASE);
        release_apply_lock();
        return;
    }
    release_apply_lock();
    LcdMapping m = {0};
    int mapped = !map_controller(&m, -1);
    if (try_apply_lock()) {
        unsigned result = pulse_if_current(&m, ticket, mapped, level);
        release_apply_lock();
        if (result == SENT)
            ZVC_FLIGHT("LCD_RPT", ticket, elapsed, level, 0);
        else
            ZVC_FLIGHT("LCD_SKIP", result, ticket, elapsed, level);
    }
    unmap(m.gates, 0x1000);
    unmap(m.tables, 0x9000);
    unmap(m.control, 0x5000);
}

/* Called under apply_lock. The producer never waits for this lock. */
static int read_preview(ZvcLcdSettings *draft, unsigned seq)
{
    for (unsigned i = 0; i < sizeof(*draft); ++i)
        ((uint8_t *)draft)[i] = __atomic_load_n((uint8_t *)&mailbox + i, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return seq && ticket() == seq;
}

static void check_preview(unsigned seq, unsigned elapsed, int level)
{
    if (!try_apply_lock())
        return;
    ZvcLcdSettings draft;
    if (__atomic_load_n(&editing, __ATOMIC_ACQUIRE) && read_preview(&draft, seq)) {
        if (level != draft.active) {
            ZVC_FLIGHT("LCD_BUSY", seq, level, elapsed, draft.active);
            release_apply_lock();
            return;
        }
        preview_ticket = seq;
        uint32_t now;
        pulse_due = elapsed >= 200 && monotonic_ms(&now, 0) && now - last_preview_ms >= 200;
        int rc = apply(&draft, -1, PREVIEW_REPAIR);
        if (!rc)
            preview_pending = boot_superseded = 1;
        else
            ZVC_FLIGHT("LCD_BUSY", seq, rc, elapsed, level);
    }
    release_apply_lock();
}

/* One fixed maintenance deadline per tick. Recompute on every wake so an
 * input storm neither accelerates nor starves the 2 s watchdog. */
static void monitor_wait(int (*read_level)(void))
{
    static unsigned seen, due;
    uint32_t start, now;
    if (!monotonic_ms(&start, 0)) {
        boot_delay(0, 500000000);
        return;
    }
    for (;;) {
        unsigned seq = ticket();
        if (!monotonic_ms(&now, 0) || now - start >= 500)
            return;
        unsigned wait = 500 - (now - start);
        if (seq) {
            if (seen != seq) {
                seen = seq;
                due = 100;
            }
            unsigned elapsed = now - __atomic_load_n(&preview_start, __ATOMIC_RELAXED);
            if (elapsed <= 560) {
                if (elapsed >= due) {
                    due = elapsed + 80;
                    check_preview(seq, elapsed, read_level());
                    continue;
                }
                if (due - elapsed < wait)
                    wait = due - elapsed;
            }
        }
        /* FUTEX_WAIT_PRIVATE compares seq in the kernel, closing the
         * publish-before-sleep race. Timeout is relative and monotonic. */
        const long delay[2] = {0, wait * 1000000u};
        long rc = pack_call(240, (long)&preview_seq, 128, seq, (long)delay, 0);
        if (rc == -110 && wait == 500 - (now - start))
            return;
        if (rc && rc != -110 && rc != -11 && rc != -4) {
            boot_delay(0, delay[1]);
            if (wait == 500 - (now - start))
                return;
        }
    }
}

static int repair_panel(int confirmed)
{
    if (!try_apply_lock())
        return 0;
    int changed = 0;
    /* Only the native monitor can validate a live preview level. */
    if (!__atomic_load_n(&editing, __ATOMIC_ACQUIRE)) {
        ZvcLcdSettings current;
        zvc_copy(&current, zvc_lcd_settings(), sizeof(current));
        current.active = zvc_lcd_current_level();
        changed = preview_pending || (has_active_profile(&current) && panel_overwritten());
        if (changed && confirmed) {
            int rc = apply(&current, -1, WATCHDOG);
            if (!rc) {
                zvc_lcd_monitor_note(preview_pending ? "abandoned preview restored at brightness" :
                                     "panel overwrite repaired at brightness", current.active);
                preview_pending = 0;
            }
            changed = 0;
        }
    }
    release_apply_lock();
    return changed;
}

void zvc_lcd_boot_restore(const volatile uint32_t *ready)
{
    if (!wait_lcd_boot(ready)) {
        zvc_lcd_monitor_note("display binding timeout; watchdog never touched panel", -110);
        return;
    }
    zvc_lcd_monitor_note("display ready: syscall panel watchdog started", 0);
    restore_lcd_at_boot();
    int changed = 0;
    while (!__atomic_load_n(&managed_monitor, __ATOMIC_ACQUIRE)) {
        boot_delay(2, 0);
        if (!__atomic_load_n(&managed_monitor, __ATOMIC_ACQUIRE))
            changed = repair_panel(changed);
    }
}

void zvc_lcd_monitor(const volatile uint32_t *ready, int (*read_level)(void))
{
    if (!wait_lcd_boot(ready))
        return;
    int changed = 0;
    int last_error = 0;
    unsigned poll = 0;
#ifdef ZVC_LCD_WRITE_TRACE
    unsigned samples = 0, repeats = 0;
    int previous_sample = -1;
#endif
    for (;;) {
        if (try_apply_lock()) {
            zvc_lcd_settings();
            release_apply_lock();
        }
        if (__atomic_load_n(&watch_enabled, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&editing, __ATOMIC_ACQUIRE)) {
            int level = read_level();
            if ((unsigned)level < ZVC_LCD_LEVELS) {
                if (!__atomic_exchange_n(&managed_monitor, 1, __ATOMIC_ACQ_REL))
                    zvc_lcd_monitor_note("native brightness monitor first sample", level);
                zvc_lcd_observe_level(level);
                if (last_error)
                    zvc_lcd_monitor_note("brightness reader recovered at level", level);
                last_error = 0;
#ifdef ZVC_LCD_WRITE_TRACE
                if (level != previous_sample) {
                    previous_sample = level;
                    samples = repeats = 0;
                } else if (repeats < 8 && ++samples == 10) {
                    zvc_lcd_monitor_note("brightness reader unchanged level", level);
                    samples = 0;
                    ++repeats;
                }
#endif
            } else if (level != last_error) {
                const char *reason = level == ZVC_LCD_NO_MODEL ? "brightness reader binding/signature unavailable" :
                    level == ZVC_LCD_QUERY_FAILED ? "brightness reader model query rejected" :
                    level == ZVC_LCD_NO_PARAM ? "brightness reader parameter missing" :
                    "brightness reader value out of range";
                zvc_lcd_monitor_note(reason, level);
                last_error = level;
            }
        }
        /* A wake batch still owns its two full restores. Only its final
         * generation needs the guarded pulse; never pulse between them. */
        if (!__atomic_load_n(&wake_refresh, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&watch_enabled, __ATOMIC_ACQUIRE))
            repeat_steady(read_level);
        if (__atomic_load_n(&wake_refresh, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&watch_enabled, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&editing, __ATOMIC_ACQUIRE) && try_apply_lock()) {
            if (!__atomic_load_n(&editing, __ATOMIC_ACQUIRE)) {
                ZvcLcdSettings current;
                zvc_copy(&current, zvc_lcd_settings(), sizeof(current));
                current.active = zvc_lcd_current_level();
                /* Claim this batch before applying. A new wake during apply
                 * must retain both of its pulses, even if the count was 2. */
                unsigned rem = __atomic_exchange_n(&wake_refresh, 0, __ATOMIC_ACQ_REL);
                if (rem && has_active_profile(&current)) {
                    int rc = apply(&current, -1, WAKE);
                    ZVC_FLIGHT("LCD_WK", rem, rc, current.active, 0);
                    if (!rc) {
                        zvc_lcd_monitor_note("wake display refresh applied at brightness", current.active);
                        --rem;
                    }
                    unsigned idle = 0;
                    if (rem)
                        __atomic_compare_exchange_n(&wake_refresh, &idle, rem, 0,
                                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
                }
            }
            release_apply_lock();
        }
        if (++poll == 4) {
            poll = 0;
            unsigned seq = ticket();
            uint32_t now;
            if (seq && monotonic_ms(&now, 0) &&
                now - __atomic_load_n(&preview_start, __ATOMIC_RELAXED) > 560)
                check_preview(seq, 0, read_level());
            else if (__atomic_load_n(&managed_monitor, __ATOMIC_ACQUIRE))
                changed = repair_panel(changed);
        }
        monitor_wait(read_level);
    }
}
#else
void zvc_lcd_note_view_open(uint32_t view_id)
{
    (void)view_id;
}
#endif

int zvc_lcd_refresh(void)
{
    zvc_lcd_stop_preview();
#ifdef ZVC_LCD_READONLY
    return 0;
#else
    if (!try_apply_lock())
        return -16;
    int rc = apply_current(zvc_lcd_settings(), -1, preview_pending ||
                           __atomic_load_n(&editing, __ATOMIC_ACQUIRE) ? CANCEL : PAGE);
    if (!rc) {
        boot_superseded = 1;
        preview_pending = 0;
    }
    release_apply_lock();
    return rc;
#endif
}

void zvc_lcd_observe_level(unsigned level)
{
    if (level >= ZVC_LCD_LEVELS)
        return;
    zvc_lcd_settings();
#ifndef ZVC_LCD_READONLY
    if (!try_apply_lock())
        return;
    if (__atomic_load_n(&editing, __ATOMIC_ACQUIRE) ||
        (repeat.restoring && __atomic_load_n(&repeat.pending, __ATOMIC_RELAXED) &&
         level != repeat.level)) {
        /* A restore request is asynchronous. Don't persist the old editor
         * brightness as a native LEVEL change while it is still in flight. */
        release_apply_lock();
        return;
    }
    unsigned previous = zvc_lcd_current_level();
    if (previous != level || (!patched && __atomic_load_n(&observed_level, __ATOMIC_RELAXED) < 0))
        brightness_pending = 1;
    if (previous != level) {
        const uint32_t transition[] = {previous, level};
        monitor_values("level changed old -> new", transition, 2);
    }
#endif
    __atomic_store_n(&observed_level, (int)level, __ATOMIC_RELEASE);
#ifndef ZVC_LCD_READONLY
    if (brightness_pending) {
        ZvcLcdSettings next;
        zvc_copy(&next, &settings, sizeof(next));
        next.active = level;
        int rc = apply(&next, -1, LEVEL);
        if (previous != level || !rc)
            zvc_lcd_monitor_note("brightness apply result", rc);
        if (!rc) {
            boot_superseded = 1;
            if (!next.enabled || !zvc_lcd_save_file(&next))
                brightness_pending = 0;
        }
    }
    release_apply_lock();
#endif
}

int zvc_lcd_commit_at_level(const ZvcLcdSettings *next, int live_level)
{
    zvc_lcd_stop_preview();
#ifdef ZVC_LCD_READONLY
    ZvcLcdSettings probe;
    zvc_copy(&probe, next, sizeof(probe));
    if ((unsigned)live_level < ZVC_LCD_LEVELS)
        probe.active = live_level;
    int rc = probe_controller(&probe);
    if (!rc) {
        zvc_copy(&settings, &probe, sizeof(settings));
        loaded = 1;
    }
    return rc;
#else
    unsigned waits = 0;
    while (!try_apply_lock()) {
        if (waits++ == 5)
            return -16;
        boot_delay(0, 50000000);
    }
    long trace = -1;
    int rc = -5;
    const ZvcLcdSettings *previous = zvc_lcd_settings();
    ZvcLcdSettings selected;
    zvc_copy(&selected, next, sizeof(selected));
    if ((unsigned)live_level < ZVC_LCD_LEVELS)
        __atomic_store_n(&observed_level, live_level, __ATOMIC_RELEASE);
    int level = __atomic_load_n(&observed_level, __ATOMIC_ACQUIRE);
    if (level >= 0)
        selected.active = level;
    next = &selected;
#ifdef ZVC_LCD_WRITE_TRACE
    trace = open_trace("/setting/zvc/lcd_write.log");
    if (trace < 0 || !VALUES(trace, "write test LCD start enabled/level", next->enabled, next->active))
        goto done;
#endif
    unsigned before = repeat.generation;
    rc = apply(next, trace, COMMIT);
    if (!rc) {
        rc = zvc_lcd_save_file(next);
        if (rc) {
            if (!apply_current(previous, trace, ROLLBACK))
                preview_pending = 0;
        } else {
            zvc_copy(&settings, next, sizeof(settings));
            __atomic_store_n(&watch_enabled, settings.enabled, __ATOMIC_RELEASE);
            boot_superseded = 1;
            brightness_pending = 0;
            preview_pending = 0;
            if (!settings.enabled)
                __atomic_store_n(&wake_refresh, 0, __ATOMIC_RELEASE);
            /* COMMIT alone waits for persistence. A failed save leaves
             * the successful ROLLBACK ticket intact. */
            if (before != repeat.generation ||
                (repeat.preview_stock && repeat.level == next->active)) {
                repeat.preview_stock = 0;
                arm_repeat();
            }
        }
    }
#ifdef ZVC_LCD_WRITE_TRACE
    VALUES(trace, "write test result", rc);
done:
    if (trace >= 0)
        PACK_CALL(6, trace, 0, 0);
#endif
    ZVC_FLIGHT("LCD_SW", next->enabled, rc, next->active, live_level);
    release_apply_lock();
    return rc;
#endif
}

int zvc_lcd_commit(const ZvcLcdSettings *next)
{
    return zvc_lcd_commit_at_level(next, -1);
}

void zvc_lcd_preset_result(unsigned preset, unsigned target, int native_level, int rc)
{
#ifdef ZVC_LCD_WRITE_TRACE
    long trace = PACK_CALL(5, "/setting/zvc/lcd_preset.log", 1 | 0x40 | 0x400 | O_NOFOLLOW, 0600);
    if (trace >= 0) {
        VALUES(trace, "preset/target/native/effective/result", preset, target, native_level,
               zvc_lcd_current_level(), rc);
        PACK_CALL(6, trace, 0, 0);
    }
#endif
}

void zvc_lcd_preset_attempt(unsigned preset, unsigned target)
{
#ifdef ZVC_LCD_WRITE_TRACE
    long trace = open_trace("/setting/zvc/lcd_preset.log");
    if (trace >= 0) {
        VALUES(trace, "target confirmed preset/target", preset, target);
        PACK_CALL(6, trace, 0, 0);
    }
#endif
}

int zvc_lcd_preview(const ZvcLcdSettings *draft)
{
#ifdef ZVC_LCD_READONLY
    return 0;
#else
    unsigned seq = 0;
    if (__atomic_load_n(&editing, __ATOMIC_ACQUIRE)) {
        uint32_t now = 0;
        monotonic_ms(&now, 0);
        __atomic_store_n(&preview_seq, 0, __ATOMIC_SEQ_CST);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        for (unsigned i = 0; i < sizeof(*draft); ++i)
            __atomic_store_n((uint8_t *)&mailbox + i, ((const uint8_t *)draft)[i], __ATOMIC_RELAXED);
        __atomic_store_n(&preview_start, now, __ATOMIC_RELAXED);
        if (!++serial)
            ++serial;
        seq = serial;
        notify_preview(seq);
        ZVC_FLIGHT("LCD_SEL", seq, draft->active, now, 0);
    }
    if (!try_apply_lock()) {
        ZVC_FLIGHT("LCD_BUSY", seq, -16, 0, draft->active);
        return -16;
    }
    preview_ticket = seq;
    int rc = apply(draft, -1, PREVIEW);
    if (!rc) {
        boot_superseded = 1;
        preview_pending = 1;
    }
    release_apply_lock();
    return rc;
#endif
}

void zvc_lcd_view_stage(unsigned stage)
{
#ifdef ZVC_LCD_WRITE_TRACE
    static const char stages[][sizeof("initialize View 32")] = {
        "prepare View 32", "open View 32", "initialize View 32", "draw View 32", "View 32 ready"
    };
    long fd = PACK_CALL(5, "/setting/zvc/lcd_view.log",
                        1 | 0x40 | O_NOFOLLOW | (stage ? 0x400 : 0x200), 0600);
    if (fd >= 0) {
        NOTE(fd, stages[stage]);
        PACK_CALL(6, fd, 0, 0);
        if (!stage)
            zvc_sync_directory(ZVC_SETTINGS);
    }
#endif
}

void zvc_lcd_view_values(const char *label, const uint32_t *values, unsigned count)
{
#ifdef ZVC_LCD_WRITE_TRACE
    long fd = PACK_CALL(5, "/setting/zvc/lcd_view.log", 1 | 0x40 | O_NOFOLLOW | 0x400, 0600);
    if (fd >= 0) {
        checkpoint(fd, label, values, count);
        PACK_CALL(6, fd, 0, 0);
    }
#endif
}
