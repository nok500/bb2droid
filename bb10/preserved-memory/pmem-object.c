/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * pmem-object — named objects in BB10's preserved memory (memory that survives a warm reset and the
 * handoff). The loader keeps its trace window and the parked core's page in objects reserved here.
 *
 *   pmem-object [-l logfile] <command>
 *     list                              objects and free space, from the text /dev/preservedmem prints
 *     toc                               read-only dump of the 32-entry table of contents (physical)
 *     reserve <name> <size hex>         what stock preserved_memory_reserve() does; prints the address
 *     write <name> <offset hex> <text>  put a marker inside an object reserved by this tool
 *     read <source> <offset hex> <length hex>   hex dump, at most 0x1000 bytes
 *     info <source> [<offset hex> <length hex>] address, size, first 64 bytes, CRC-32
 *
 *   <name>    bb2droid_ followed by [a-z0-9_], 10 to 31 characters (reserve, write)
 *   <source>  <name>                  object found by the lookup devctl, read through physical memory
 *             shm:<name>              /dev/shmem/<name>, the copy stock exports after a reset
 *             file:<path>             any file, e.g. /var/log/preservedmem_reset_preserved.tmp.<time>
 *             pa:<address hex>:<size hex>   physical memory, read-only
 *
 * Exit: 0 ok, 1 usage, 2 a call failed, 3 negative result (not found, no space, mismatch),
 * 4 signal during a guarded access, 5 signal elsewhere, 6 refused by a guard.
 *
 * What it may touch: one devctl call site, limited to the two commands the stock daemon accepts
 * (0xC0980501 reserve, 0xC0980502 lookup). One writable physical mapping (map_rw_object), limited
 * to a byte range inside an object whose name starts with "bb2droid_" and which the daemon itself
 * reported. The table of contents is only ever read. Every other physical access goes through
 * tio_map_ro() (PROT_READ|PROT_NOCACHE). No ThreadCtl, no I/O privilege.
 *
 * Message layout and daemon behaviour are summarised in README.md.
 */
#include <devctl.h>
#include <stddef.h>

/* pmem-object needs only TrustZone RAM and the preserved-memory region of the profile, so it
 * may be built with a profile that is not complete yet: it is the tool that measures the rest
 * of preserved memory (the free tail, the table of contents) on a new phone. */
#define TIO_PARTIAL_PROFILE
#include "../common/toolio.h"
#if !defined(DEV_PMEM_BASE) || !defined(DEV_PMEM_SIZE)
#error "the device profile lacks the preserved-memory region (DEV_PMEM_BASE, DEV_PMEM_SIZE)"
#endif

#define PMEM_DEV "/dev/preservedmem"
#define PMEM_SHM_DIR "/dev/shmem/"

/* The region startup reserves on this device (on the Classic: "-p 0xBF1F7000,0xE00000,preservedmem"). The tool
 * refuses to work when the daemon reports another base, rather than guess. */
#define PMEM_BASE DEV_PMEM_BASE /* devices/<device>/bb10/device-profile.h */
#define PMEM_SIZE DEV_PMEM_SIZE
#define PMEM_END (PMEM_BASE + PMEM_SIZE)  /* exclusive */
#define PMEM_TOC_BYTES 0xC00u             /* 32 entries of 0x60 bytes */
#define PMEM_DATA (PMEM_BASE + TIO_PAGE)  /* first byte after the table-of-contents page */
#define PMEM_ENTRY_BYTES 0x60u
#define PMEM_ENTRIES 32u
#define PMEM_MAGIC_LOW 0xBEEFBEEFu        /* entry magic is the 64-bit value 0x00000000BEEFBEEF */

#define NAME_BYTES 0x40u
#define OWN_NAME_MAX 31u
#define OWN_PREFIX "bb2droid_"
#define OWN_NAME_MIN (sizeof OWN_PREFIX) /* the prefix and at least one more character */
#define RESERVE_MAX 0x100000u
#define WRITE_MAX 256u
#define READ_MAX 0x1000u
#define SOURCE_MAX 0x1000000u

/* devctl payload, 0x98 bytes: what the stock client library sends for reserve and lookup and the
 * stock daemon answers. */
struct pmem_msg {
    char name[NAME_BYTES];       /* in */
    uint64_t paddr;              /* out: physical address of the object */
    uint64_t size;               /* in for reserve, out for lookup */
    uint64_t region_paddr;       /* out: physical address of the whole region */
    char typed_name[NAME_BYTES]; /* out: typed memory name, "/preservedmem" */
};

#define DCMD_PMEM_RESERVE ((uint32_t)__DIOTF(_DCMD_MISC, 0x01, struct pmem_msg))
#define DCMD_PMEM_LOOKUP ((uint32_t)__DIOTF(_DCMD_MISC, 0x02, struct pmem_msg))

_Static_assert(sizeof(struct pmem_msg) == 0x98, "preservedmem devctl payload is 0x98 bytes");
_Static_assert(offsetof(struct pmem_msg, paddr) == 0x40, "paddr offset");
_Static_assert(offsetof(struct pmem_msg, size) == 0x48, "size offset");
_Static_assert(offsetof(struct pmem_msg, region_paddr) == 0x50, "region offset");
_Static_assert(DCMD_PMEM_RESERVE == 0xC0980501u, "reserve devctl");
_Static_assert(DCMD_PMEM_LOOKUP == 0xC0980502u, "lookup devctl");

struct object {
    char name[NAME_BYTES];
    uint32_t pa;
    uint32_t size;
};

struct listing {
    uint32_t base;
    uint32_t size;
    uint32_t count;
    struct object objects[PMEM_ENTRIES];
    uint32_t free_pa;   /* where the daemon will place the next object */
    uint32_t free_size; /* bytes left, as the daemon counts them */
};

static uint32_t crc_table[256];

static void crc_init(void)
{
    uint32_t i, bit, value;

    for (i = 0; i < 256; i++) {
        value = i;
        for (bit = 0; bit < 8; bit++)
            value = value & 1 ? 0xEDB88320u ^ value >> 1 : value >> 1;
        crc_table[i] = value;
    }
}

/* CRC-32 (IEEE, reflected). */
static uint32_t crc32_update(uint32_t crc, const void *data, size_t size)
{
    const uint8_t *bytes = data;

    crc = ~crc;
    while (size--)
        crc = crc_table[(crc ^ *bytes++) & 0xFF] ^ crc >> 8;
    return ~crc;
}

static uint32_t page_up(uint32_t value)
{
    return (value + TIO_PAGE - 1) & ~(TIO_PAGE - 1);
}

static int usage(void)
{
    out("usage: pmem-object [-l logfile] <command>\n"
        "  list\n"
        "  toc\n"
        "  reserve <name> <size hex>\n"
        "  write <name> <offset hex> <text>\n"
        "  read <source> <offset hex> <length hex>\n"
        "  info <source> [<offset hex> <length hex>]\n"
        "  name: bb2droid_[a-z0-9_]+, 10-31 characters\n"
        "  source: <name> | shm:<name> | file:<path> | pa:<address hex>:<size hex>\n");
    return tio_end(1, "usage");
}

/* ---------- names ---------- */

/* Any object name the daemon could hold: 1-63 characters, no '/', nothing that needs quoting. */
static int name_ok(const char *name)
{
    size_t length = strlen(name), i;

    if (length == 0 || length >= NAME_BYTES)
        return 0;
    for (i = 0; i < length; i++) {
        char c = name[i];

        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
              c == '-' || c == '.'))
            return 0;
    }
    return name[0] != '.';
}

/* Names this tool creates and writes: the prefix "bb2droid_", then lower case, digits and '_';
 * 10-31 characters in all. */
static int own_name_ok(const char *name)
{
    size_t length = strlen(name), i;

    if (length < OWN_NAME_MIN || length > OWN_NAME_MAX || strncmp(name, OWN_PREFIX, sizeof OWN_PREFIX - 1) != 0)
        return 0;
    for (i = 0; i < length; i++) {
        char c = name[i];

        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    return 1;
}

/* ---------- the daemon: text listing and the two devctls ---------- */

/* Reads everything /dev/preservedmem prints (what `cat` shows). Read-only open. */
static int read_device_text(char *text, size_t capacity)
{
    size_t used = 0;
    int fd, rounds;

    fd = open(PMEM_DEV, O_RDONLY);
    if (fd < 0) {
        out("PMEM open %s (read-only) failed errno=%d(%s)\n", PMEM_DEV, errno, strerror(errno));
        return -1;
    }
    for (rounds = 0; rounds < 64 && used + 1 < capacity; rounds++) {
        ssize_t got = read(fd, text + used, capacity - 1 - used);

        if (got < 0) {
            out("PMEM read %s failed errno=%d(%s)\n", PMEM_DEV, errno, strerror(errno));
            close(fd);
            return -1;
        }
        if (got == 0)
            break;
        used += (size_t)got;
    }
    close(fd);
    text[used] = 0;
    return 0;
}

/* Number after `key` inside [line, end). 0 when the key is absent or the number is malformed. */
static int field_u32(const char *line, const char *end, const char *key, int base, uint32_t *value)
{
    const char *at = strstr(line, key);
    unsigned long long parsed;
    char *stop;

    if (!at || at >= end)
        return 0;
    at += strlen(key);
    errno = 0;
    parsed = strtoull(at, &stop, base);
    if (errno || stop == at || parsed > 0xFFFFFFFFull)
        return 0;
    *value = (uint32_t)parsed;
    return 1;
}

/*
 * Parses the daemon's text, which has these two line formats:
 *   Preserved memory physical address: 0x%08x, size: %u (0x%x) bytes, typed memory name: "%s"
 *   %u. name: "%s", physical address: 0x%08x, size: %u bytes
 * Returns 0, or -1 when the header or an object line does not parse or does not fit the region.
 */
static int parse_listing(char *text, struct listing *list)
{
    char *line = text;
    uint32_t next;

    memset(list, 0, sizeof(*list));
    while (*line) {
        char *end = strchr(line, '\n');
        const char *quote, *close_quote;
        size_t length;

        if (!end)
            end = line + strlen(line);
        if (strncmp(line, "Preserved memory physical address:", 34) == 0) {
            if (!field_u32(line, end, "physical address: 0x", 16, &list->base) ||
                !field_u32(line, end, ", size: ", 10, &list->size))
                return -1;
        } else if (*line >= '0' && *line <= '9') {
            struct object *object;

            if (list->count == PMEM_ENTRIES)
                return -1;
            object = &list->objects[list->count];
            quote = strstr(line, "name: \"");
            if (!quote || quote >= end)
                return -1;
            quote += 7;
            close_quote = strchr(quote, '"');
            if (!close_quote || close_quote >= end)
                return -1;
            length = (size_t)(close_quote - quote);
            if (length == 0 || length >= NAME_BYTES)
                return -1;
            memcpy(object->name, quote, length);
            object->name[length] = 0;
            if (!field_u32(close_quote, end, "physical address: 0x", 16, &object->pa) ||
                !field_u32(close_quote, end, ", size: ", 10, &object->size))
                return -1;
            list->count++;
        }
        line = *end ? end + 1 : end;
    }
    if (list->base == 0 || list->size < 2 * TIO_PAGE || (uint64_t)list->base + list->size > 0x100000000ull)
        return -1;
    /* The daemon hands out page-rounded pieces in order, so the next one starts after the last. */
    next = list->base + TIO_PAGE;
    {
        uint32_t i;

        for (i = 0; i < list->count; i++) {
            const struct object *object = &list->objects[i];
            uint64_t object_end = (uint64_t)object->pa + page_up(object->size);

            if (object->pa < list->base + TIO_PAGE || object->size == 0 ||
                object_end > (uint64_t)list->base + list->size)
                return -1;
            if (object_end > next)
                next = (uint32_t)object_end;
        }
    }
    list->free_pa = next;
    list->free_size = list->base + list->size - next;
    return 0;
}

static int load_listing(struct listing *list, int echo)
{
    static char text[8192];
    char *line;

    if (read_device_text(text, sizeof(text)) != 0)
        return 2;
    if (echo) {
        for (line = text; *line;) {
            char *end = strchr(line, '\n');
            int length = end ? (int)(end - line) : (int)strlen(line);

            out("PMEM dev | %.*s\n", length, line);
            line += length + (end ? 1 : 0);
        }
    }
    if (parse_listing(text, list) != 0) {
        out("PMEM the text from %s did not parse as a region header plus object lines\n", PMEM_DEV);
        return 3;
    }
    if (list->base != PMEM_BASE || list->size != PMEM_SIZE) {
        out("PMEM region base=0x%08lx size=0x%lx differs from the expected 0x%08lx/0x%lx: refusing "
            "to go on\n",
            (unsigned long)list->base, (unsigned long)list->size, (unsigned long)PMEM_BASE,
            (unsigned long)PMEM_SIZE);
        return 6;
    }
    return 0;
}

/*
 * The only devctl call site. Opens the device read-write because the daemon rejects a devctl on
 * a descriptor without write access, sends one of the two stock commands
 * and closes. Returns 0 with *status = the daemon's own result (0, or 12 for "no such object" /
 * "no room"), -1 when the open or the message itself failed.
 */
__attribute__((noinline)) static int pmem_call(uint32_t dcmd, const char *name, uint32_t size,
                                               struct pmem_msg *msg, int *status)
{
    int fd, result;

    if ((dcmd != DCMD_PMEM_RESERVE && dcmd != DCMD_PMEM_LOOKUP) || !name_ok(name))
        return -1;
    memset(msg, 0, sizeof(*msg));
    memcpy(msg->name, name, strlen(name));
    msg->size = size;
    fd = open(PMEM_DEV, O_RDWR);
    if (fd < 0) {
        out("PMEM open %s (read-write) failed errno=%d(%s)\n", PMEM_DEV, errno, strerror(errno));
        return -1;
    }
    *status = 0;
    result = devctl(fd, (int)dcmd, msg, sizeof(*msg), status);
    close(fd);
    if (result != EOK) {
        out("PMEM devctl 0x%08lx name=%s failed result=%d(%s)\n", (unsigned long)dcmd, name, result,
            strerror(result));
        return -1;
    }
    return 0;
}

/* An address/size pair the daemon returned must be a 32-bit range inside the data part. */
static int reply_range_ok(const struct pmem_msg *msg, uint32_t size)
{
    return msg->region_paddr == PMEM_BASE && msg->paddr >= PMEM_DATA && size != 0 &&
           msg->paddr + size <= PMEM_END;
}

/* 0 found, 3 not found, 2 call failed, 6 the reply does not fit the expected region. */
static int lookup(const char *name, uint32_t *pa, uint32_t *size)
{
    struct pmem_msg msg;
    int status;

    if (pmem_call(DCMD_PMEM_LOOKUP, name, 0, &msg, &status) != 0)
        return 2;
    if (status != 0) {
        out("PMEM lookup name=%s not found (daemon status=%d)\n", name, status);
        return 3;
    }
    if (msg.size > 0xFFFFFFFFull || !reply_range_ok(&msg, (uint32_t)msg.size)) {
        out("PMEM lookup name=%s reply pa=0x%08lx%08lx size=0x%08lx%08lx region=0x%08lx%08lx is "
            "outside 0x%08lx-0x%08lx: refusing\n",
            name, (unsigned long)(msg.paddr >> 32), (unsigned long)msg.paddr,
            (unsigned long)(msg.size >> 32), (unsigned long)msg.size,
            (unsigned long)(msg.region_paddr >> 32), (unsigned long)msg.region_paddr,
            (unsigned long)PMEM_DATA, (unsigned long)(PMEM_END - 1));
        return 6;
    }
    *pa = (uint32_t)msg.paddr;
    *size = (uint32_t)msg.size;
    out("PMEM lookup name=%s pa=0x%08lx size=0x%lx\n", name, (unsigned long)*pa, (unsigned long)*size);
    return 0;
}

static const char *rc_verdict(int rc, const char *ok)
{
    return rc == 0 ? ok
         : rc == 2 ? "CALL-FAILED"
         : rc == 3 ? "NEGATIVE"
         : rc == 4 ? "FAULT"
         : rc == 6 ? "REFUSED"
                   : "ERROR";
}

/* ---------- list / toc ---------- */

static void print_listing(const struct listing *list)
{
    uint32_t i;

    out("PMEM region pa=0x%08lx size=0x%lx end=0x%08lx\n", (unsigned long)list->base,
        (unsigned long)list->size, (unsigned long)(list->base + list->size - 1));
    for (i = 0; i < list->count; i++) {
        const struct object *object = &list->objects[i];

        out("PMEM object n=%lu name=%s pa=0x%08lx size=0x%lx next=0x%08lx\n", (unsigned long)i + 1,
            object->name, (unsigned long)object->pa, (unsigned long)object->size,
            (unsigned long)(object->pa + page_up(object->size)));
    }
    out("PMEM free pa=0x%08lx size=0x%lx (%lu KiB) entries=%lu/%lu\n", (unsigned long)list->free_pa,
        (unsigned long)list->free_size, (unsigned long)(list->free_size / 1024u),
        (unsigned long)list->count, (unsigned long)PMEM_ENTRIES);
}

static int cmd_list(void)
{
    static struct listing list;
    int rc = load_listing(&list, 1);

    if (rc)
        return tio_end(rc, rc_verdict(rc, ""));
    print_listing(&list);
    return tio_end(0, "LIST-OK");
}

/* Guarded copy out of a read-only physical mapping. 0, or 4 after a fault. */
static int copy_from_map(const struct tio_map *map, uint32_t offset, void *buffer, uint32_t length)
{
    volatile uint32_t i;
    uint8_t *bytes = buffer;

    if (TIO_GUARD()) {
        for (i = 0; i < length; i++)
            bytes[i] = map->p[offset + i];
        TIO_UNGUARD();
        return 0;
    }
    out("PMEM read pa=0x%08lx", (unsigned long)(map->pa + offset + i));
    tio_report_fault();
    return 4;
}

/* Byte sum the daemon stores at +0x58: bytes 0x00-0x57 of the entry. */
static uint32_t entry_sum(const uint8_t *entry)
{
    uint32_t sum = 0, i;

    for (i = 0; i < 0x58; i++)
        sum += entry[i];
    return sum;
}

static uint32_t le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static int cmd_toc(void)
{
    static uint8_t toc[PMEM_TOC_BYTES];
    struct tio_map map;
    uint32_t i, valid = 0;
    int rc = tio_map_ro(PMEM_BASE, PMEM_TOC_BYTES, &map);

    if (rc)
        return tio_end(tio_map_rc(rc), tio_map_verdict(rc));
    rc = copy_from_map(&map, 0, toc, PMEM_TOC_BYTES);
    tio_unmap(&map);
    if (rc)
        return tio_end(rc, "FAULT");
    for (i = 0; i < PMEM_ENTRIES; i++) {
        const uint8_t *entry = toc + i * PMEM_ENTRY_BYTES;
        uint32_t stored = le32(entry + 0x58), computed = entry_sum(entry);
        char name[NAME_BYTES + 1];
        uint32_t k;

        if (le32(entry) != PMEM_MAGIC_LOW || le32(entry + 4) != 0) {
            out("PMEM toc i=%lu magic=0x%08lx%08lx: not an entry, the daemon stops here\n",
                (unsigned long)i, (unsigned long)le32(entry + 4), (unsigned long)le32(entry));
            break;
        }
        for (k = 0; k < NAME_BYTES; k++) {
            uint8_t c = entry[0x18 + k];

            name[k] = c == 0 ? 0 : (c >= 0x20 && c < 0x7F) ? (char)c : '?';
            if (c == 0)
                break;
        }
        name[k] = 0;
        out("PMEM toc i=%lu offset=0x%08lx%08lx size=0x%08lx%08lx name=%s sum stored=0x%lx "
            "computed=0x%lx %s\n",
            (unsigned long)i, (unsigned long)le32(entry + 0x0C), (unsigned long)le32(entry + 0x08),
            (unsigned long)le32(entry + 0x14), (unsigned long)le32(entry + 0x10), name,
            (unsigned long)stored, (unsigned long)computed, stored == computed ? "ok" : "MISMATCH");
        valid++;
    }
    out("PMEM toc entries=%lu\n", (unsigned long)valid);
    return tio_end(0, "TOC-OK");
}

/* ---------- reserve ---------- */

static int cmd_reserve(const char *name, const char *size_text)
{
    static struct listing list;
    struct pmem_msg msg;
    uint32_t size, pa = 0, have = 0, check_pa = 0, check_size = 0;
    int status, rc;

    if (!own_name_ok(name)) {
        out("PMEM reserve name=%s refused: the name must be bb2droid_[a-z0-9_]+, 10-%lu characters\n", name,
            (unsigned long)OWN_NAME_MAX);
        return tio_end(6, "REFUSED");
    }
    if (tio_parse_u32(size_text, 16, &size) != 0 || size == 0 || size > RESERVE_MAX) {
        out("PMEM reserve size=%s refused: hex, 1 to 0x%lx\n", size_text, (unsigned long)RESERVE_MAX);
        return tio_end(6, "REFUSED");
    }
    rc = lookup(name, &pa, &have);
    if (rc == 0) {
        out("PMEM reserve name=%s pa=0x%08lx size=0x%lx existing=1\n", name, (unsigned long)pa,
            (unsigned long)have);
        if (have < size) {
            out("PMEM reserve the existing object is smaller than the 0x%lx asked for; it cannot "
                "grow before the next boot\n",
                (unsigned long)size);
            return tio_end(3, "EXISTS-SMALLER");
        }
        return tio_end(0, "RESERVE-EXISTING");
    }
    if (rc != 3)
        return tio_end(rc, rc_verdict(rc, ""));

    rc = load_listing(&list, 0);
    if (rc)
        return tio_end(rc, rc_verdict(rc, ""));
    print_listing(&list);
    if (list.count >= PMEM_ENTRIES || page_up(size) > list.free_size) {
        out("PMEM reserve name=%s size=0x%lx does not fit: free=0x%lx entries=%lu/%lu\n", name,
            (unsigned long)size, (unsigned long)list.free_size, (unsigned long)list.count,
            (unsigned long)PMEM_ENTRIES);
        return tio_end(3, "NO-SPACE");
    }
    out("PMEM reserve name=%s size=0x%lx expecting pa=0x%08lx, calling the daemon\n", name,
        (unsigned long)size, (unsigned long)list.free_pa);
    if (pmem_call(DCMD_PMEM_RESERVE, name, size, &msg, &status) != 0)
        return tio_end(2, "CALL-FAILED");
    if (status != 0) {
        out("PMEM reserve name=%s refused by the daemon status=%d(%s)\n", name, status,
            strerror(status));
        return tio_end(3, "DAEMON-REFUSED");
    }
    if (!reply_range_ok(&msg, size)) {
        out("PMEM reserve reply pa=0x%08lx%08lx region=0x%08lx%08lx is outside the expected region\n",
            (unsigned long)(msg.paddr >> 32), (unsigned long)msg.paddr,
            (unsigned long)(msg.region_paddr >> 32), (unsigned long)msg.region_paddr);
        return tio_end(6, "REFUSED");
    }
    pa = (uint32_t)msg.paddr;
    out("PMEM reserve name=%s pa=0x%08lx size=0x%lx existing=0\n", name, (unsigned long)pa,
        (unsigned long)size);
    if (pa != list.free_pa)
        out("PMEM reserve note: the address differs from the expected 0x%08lx (another object was "
            "reserved in between)\n",
            (unsigned long)list.free_pa);
    rc = lookup(name, &check_pa, &check_size);
    if (rc != 0 || check_pa != pa || check_size != size) {
        out("PMEM reserve check failed: lookup rc=%d pa=0x%08lx size=0x%lx\n", rc,
            (unsigned long)check_pa, (unsigned long)check_size);
        return tio_end(3, "CHECK-MISMATCH");
    }
    return tio_end(0, "RESERVED");
}

/* ---------- sources for read / info ---------- */

enum source_kind { SOURCE_PHYS, SOURCE_FILE };

struct source {
    enum source_kind kind;
    const char *label;
    uint32_t pa;   /* SOURCE_PHYS */
    uint32_t size; /* bytes available */
    struct tio_map map;
    int fd;
};

static int parse_pa_spec(const char *spec, uint32_t *pa, uint32_t *size)
{
    char address[16];
    const char *colon = strchr(spec, ':');
    size_t length;

    if (!colon)
        return -1;
    length = (size_t)(colon - spec);
    if (length == 0 || length >= sizeof(address))
        return -1;
    memcpy(address, spec, length);
    address[length] = 0;
    if (tio_parse_u32(address, 16, pa) != 0 || tio_parse_u32(colon + 1, 16, size) != 0)
        return -1;
    return 0;
}

/* 0 ok; otherwise the exit code. On success the caller must call source_close(). */
static int source_open(const char *spec, struct source *source)
{
    static char path[160];
    int rc;

    memset(source, 0, sizeof(*source));
    source->fd = -1;
    source->label = spec;
    if (strncmp(spec, "shm:", 4) == 0 || strncmp(spec, "file:", 5) == 0) {
        long end;

        if (spec[0] == 's') {
            if (!name_ok(spec + 4)) {
                out("PMEM source %s refused: bad object name\n", spec);
                return 6;
            }
            snprintf(path, sizeof(path), "%s%s", PMEM_SHM_DIR, spec + 4);
        } else {
            if (strlen(spec + 5) == 0 || strlen(spec + 5) >= sizeof(path)) {
                out("PMEM source %s refused: bad path\n", spec);
                return 6;
            }
            snprintf(path, sizeof(path), "%s", spec + 5);
        }
        source->kind = SOURCE_FILE;
        source->fd = open(path, O_RDONLY);
        if (source->fd < 0) {
            out("PMEM open %s failed errno=%d(%s)\n", path, errno, strerror(errno));
            return errno == ENOENT ? 3 : 2;
        }
        end = (long)lseek(source->fd, 0, SEEK_END);
        if (end < 0 || (unsigned long)end > SOURCE_MAX) {
            out("PMEM %s size %ld is not usable (limit 0x%lx)\n", path, end, (unsigned long)SOURCE_MAX);
            close(source->fd);
            source->fd = -1;
            return 2;
        }
        source->size = (uint32_t)end;
        out("PMEM source %s kind=file path=%s size=0x%lx\n", spec, path, (unsigned long)source->size);
        return 0;
    }
    source->kind = SOURCE_PHYS;
    if (strncmp(spec, "pa:", 3) == 0) {
        if (parse_pa_spec(spec + 3, &source->pa, &source->size) != 0) {
            out("PMEM source %s refused: expected pa:<address hex>:<size hex>\n", spec);
            return 6;
        }
    } else {
        if (!name_ok(spec)) {
            out("PMEM source %s refused: bad object name\n", spec);
            return 6;
        }
        rc = lookup(spec, &source->pa, &source->size);
        if (rc)
            return rc;
    }
    if (source->size == 0 || source->size > SOURCE_MAX) {
        out("PMEM source %s refused: size 0x%lx (limit 0x%lx)\n", spec, (unsigned long)source->size,
            (unsigned long)SOURCE_MAX);
        return 6;
    }
    rc = tio_map_ro(source->pa, source->size, &source->map);
    if (rc)
        return tio_map_rc(rc);
    out("PMEM source %s kind=phys pa=0x%08lx size=0x%lx\n", spec, (unsigned long)source->pa,
        (unsigned long)source->size);
    return 0;
}

static void source_close(struct source *source)
{
    if (source->kind == SOURCE_PHYS)
        tio_unmap(&source->map);
    else if (source->fd >= 0)
        close(source->fd);
    source->fd = -1;
}

/* Copies [offset, offset+length) of the source; the caller checked the range. 0 or an exit code. */
static int source_get(struct source *source, uint32_t offset, void *buffer, uint32_t length)
{
    uint32_t done = 0;

    if (source->kind == SOURCE_PHYS)
        return copy_from_map(&source->map, offset, buffer, length);
    if (lseek(source->fd, (off_t)offset, SEEK_SET) < 0) {
        out("PMEM lseek to 0x%lx failed errno=%d(%s)\n", (unsigned long)offset, errno, strerror(errno));
        return 2;
    }
    while (done < length) {
        ssize_t got = read(source->fd, (char *)buffer + done, length - done);

        if (got <= 0) {
            out("PMEM read at 0x%lx returned %ld errno=%d\n", (unsigned long)(offset + done), (long)got,
                errno);
            return 2;
        }
        done += (uint32_t)got;
    }
    return 0;
}

static int range_ok(const struct source *source, uint32_t offset, uint32_t length)
{
    return length != 0 && offset <= source->size && length <= source->size - offset;
}

static void hex_lines(const char *what, uint32_t first_offset, const uint8_t *bytes, uint32_t length)
{
    uint32_t at, i;

    for (at = 0; at < length; at += 16) {
        char line[120];
        uint32_t count = length - at < 16 ? length - at : 16;
        int used = snprintf(line, sizeof(line), "PMEM %s +0x%06lx:", what, (unsigned long)(first_offset + at));

        for (i = 0; i < 16; i++) {
            if (i < count)
                used += snprintf(line + used, sizeof(line) - (size_t)used, " %02x", bytes[at + i]);
            else
                used += snprintf(line + used, sizeof(line) - (size_t)used, "   ");
        }
        used += snprintf(line + used, sizeof(line) - (size_t)used, " |");
        for (i = 0; i < count; i++)
            line[used++] = bytes[at + i] >= 0x20 && bytes[at + i] < 0x7F ? (char)bytes[at + i] : '.';
        line[used++] = '|';
        line[used] = 0;
        out("%s\n", line);
    }
}

static int cmd_read(const char *spec, const char *offset_text, const char *length_text)
{
    static uint8_t buffer[READ_MAX];
    struct source source;
    uint32_t offset, length;
    int rc;

    if (tio_parse_u32(offset_text, 16, &offset) != 0 || tio_parse_u32(length_text, 16, &length) != 0 ||
        length == 0 || length > READ_MAX)
        return usage();
    rc = source_open(spec, &source);
    if (rc)
        return tio_end(rc, rc_verdict(rc, ""));
    if (!range_ok(&source, offset, length)) {
        out("PMEM read offset=0x%lx length=0x%lx refused: outside the 0x%lx bytes of %s\n",
            (unsigned long)offset, (unsigned long)length, (unsigned long)source.size, spec);
        source_close(&source);
        return tio_end(6, "REFUSED");
    }
    rc = source_get(&source, offset, buffer, length);
    source_close(&source);
    if (rc)
        return tio_end(rc, rc_verdict(rc, ""));
    hex_lines("read", offset, buffer, length);
    out("PMEM read src=%s offset=0x%lx length=0x%lx crc32=0x%08lx\n", spec, (unsigned long)offset,
        (unsigned long)length, (unsigned long)crc32_update(0, buffer, length));
    return tio_end(0, "READ-OK");
}

static int cmd_info(const char *spec, const char *offset_text, const char *length_text)
{
    static uint8_t chunk[0x4000];
    struct source source;
    uint32_t offset = 0, length = 0, done = 0, crc = 0, nonzero = 0, head;
    int rc;

    if (offset_text && (tio_parse_u32(offset_text, 16, &offset) != 0 ||
                        tio_parse_u32(length_text, 16, &length) != 0 || length == 0))
        return usage();
    rc = source_open(spec, &source);
    if (rc)
        return tio_end(rc, rc_verdict(rc, ""));
    if (!offset_text)
        length = source.size;
    if (!range_ok(&source, offset, length)) {
        out("PMEM info offset=0x%lx length=0x%lx refused: outside the 0x%lx bytes of %s\n",
            (unsigned long)offset, (unsigned long)length, (unsigned long)source.size, spec);
        source_close(&source);
        return tio_end(6, "REFUSED");
    }
    head = length < 64 ? length : 64;
    while (done < length) {
        uint32_t part = length - done < sizeof(chunk) ? length - done : (uint32_t)sizeof(chunk), i;

        rc = source_get(&source, offset + done, chunk, part);
        if (rc) {
            source_close(&source);
            return tio_end(rc, rc_verdict(rc, ""));
        }
        if (done == 0)
            hex_lines("info", offset, chunk, head);
        for (i = 0; i < part; i++)
            nonzero += chunk[i] != 0;
        crc = crc32_update(crc, chunk, part);
        done += part;
    }
    if (source.kind == SOURCE_PHYS)
        out("PMEM info src=%s pa=0x%08lx size=0x%lx offset=0x%lx length=0x%lx crc32=0x%08lx "
            "nonzero=%lu\n",
            spec, (unsigned long)source.pa, (unsigned long)source.size, (unsigned long)offset,
            (unsigned long)length, (unsigned long)crc, (unsigned long)nonzero);
    else
        out("PMEM info src=%s size=0x%lx offset=0x%lx length=0x%lx crc32=0x%08lx nonzero=%lu\n", spec,
            (unsigned long)source.size, (unsigned long)offset, (unsigned long)length, (unsigned long)crc,
            (unsigned long)nonzero);
    source_close(&source);
    return tio_end(0, "INFO-OK");
}

/* ---------- write ---------- */

/*
 * The only writable physical mapping in the program. The range must lie inside the object, the
 * object inside the data part of the preserved region (never the table-of-contents page).
 * NULL with *refused = 1 when a check said no, NULL with *refused = 0 when mmap failed.
 */
__attribute__((noinline)) static volatile uint8_t *map_rw_object(uint32_t object_pa, uint32_t object_size,
                                                                 uint32_t offset, uint32_t length,
                                                                 void **base, size_t *span, int *refused)
{
    uint32_t first, page;
    uint64_t mapped;
    void *va;

    *refused = 1;
    if (object_pa < PMEM_DATA || object_size == 0 || (uint64_t)object_pa + object_size > PMEM_END ||
        length == 0 || offset > object_size || length > object_size - offset)
        return NULL;
    *refused = 0;
    first = object_pa + offset;
    page = first & ~(TIO_PAGE - 1);
    mapped = (((uint64_t)first + length + TIO_PAGE - 1) & ~(uint64_t)(TIO_PAGE - 1)) - page;
    out("PMEM map-rw pa=0x%08lx len=0x%lx prot=READ|WRITE|NOCACHE flags=PHYS|SHARED calling\n",
        (unsigned long)page, (unsigned long)mapped);
    va = mmap64(NULL, (size_t)mapped, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_SHARED, NOFD,
                (off64_t)page);
    if (va == MAP_FAILED) {
        out("PMEM map-rw failed errno=%d(%s)\n", errno, strerror(errno));
        return NULL;
    }
    *base = va;
    *span = (size_t)mapped;
    return (volatile uint8_t *)va + (first - page);
}

static int cmd_write(const char *name, const char *offset_text, const char *text)
{
    static uint8_t back[WRITE_MAX];
    struct tio_map map;
    volatile uint8_t *target;
    volatile uint32_t i;
    uint32_t offset, length = (uint32_t)strlen(text), pa, size;
    void *base = NULL;
    size_t span = 0;
    int refused = 0, rc, sync_result, sync_errno;

    if (!own_name_ok(name)) {
        out("PMEM write name=%s refused: this tool writes only into bb2droid_* objects it reserved\n", name);
        return tio_end(6, "REFUSED");
    }
    if (tio_parse_u32(offset_text, 16, &offset) != 0)
        return usage();
    if (length == 0 || length > WRITE_MAX) {
        out("PMEM write refused: the text must be 1 to %lu bytes\n", (unsigned long)WRITE_MAX);
        return tio_end(6, "REFUSED");
    }
    rc = lookup(name, &pa, &size);
    if (rc)
        return tio_end(rc, rc_verdict(rc, ""));
    if (offset > size || length > size - offset) {
        out("PMEM write offset=0x%lx length=0x%lx refused: outside the 0x%lx bytes of %s\n",
            (unsigned long)offset, (unsigned long)length, (unsigned long)size, name);
        return tio_end(6, "REFUSED");
    }
    target = map_rw_object(pa, size, offset, length, &base, &span, &refused);
    if (!target)
        return tio_end(refused ? 6 : 2, refused ? "REFUSED" : "MAP-FAILED");
    out("PMEM write name=%s pa=0x%08lx offset=0x%lx length=0x%lx writing\n", name,
        (unsigned long)(pa + offset), (unsigned long)offset, (unsigned long)length);
    if (TIO_GUARD()) {
        for (i = 0; i < length; i++)
            target[i] = (uint8_t)text[i];
        TIO_UNGUARD();
    } else {
        out("PMEM write pa=0x%08lx", (unsigned long)(pa + offset + i));
        tio_report_fault();
        munmap(base, span);
        return tio_end(4, "FAULT");
    }
    errno = 0;
    sync_result = msync(base, span, MS_SYNC | MS_CACHE_ONLY);
    sync_errno = errno;
    out("PMEM write done; msync(MS_SYNC|MS_CACHE_ONLY) ret=%d errno=%d (informational: the mapping "
        "is uncached)\n",
        sync_result, sync_errno);
    munmap(base, span);

    rc = tio_map_ro(pa + offset, length, &map);
    if (rc)
        return tio_end(tio_map_rc(rc), tio_map_verdict(rc));
    rc = copy_from_map(&map, 0, back, length);
    tio_unmap(&map);
    if (rc)
        return tio_end(rc, "FAULT");
    for (i = 0; i < length && back[i] == (uint8_t)text[i]; i++)
        ;
    if (i != length) {
        out("PMEM write verify: read-back differs at offset 0x%lx\n", (unsigned long)(offset + i));
        return tio_end(3, "VERIFY-MISMATCH");
    }
    out("PMEM write verify name=%s pa=0x%08lx offset=0x%lx length=0x%lx crc32=0x%08lx read-back "
        "matches\n",
        name, (unsigned long)(pa + offset), (unsigned long)offset, (unsigned long)length,
        (unsigned long)crc32_update(0, back, length));
    return tio_end(0, "WRITTEN");
}

int main(int argc, char **argv)
{
    int index = tio_begin("PMEM", argc, argv);
    int count = argc - index;
    const char *command = count > 0 ? argv[index] : "";

    crc_init();
    if (tio_risky) {
        out("PMEM --risky has no meaning for this tool\n");
        return usage();
    }
    if (strcmp(command, "list") == 0 && count == 1)
        return cmd_list();
    if (strcmp(command, "toc") == 0 && count == 1)
        return cmd_toc();
    if (strcmp(command, "reserve") == 0 && count == 3)
        return cmd_reserve(argv[index + 1], argv[index + 2]);
    if (strcmp(command, "write") == 0 && count == 4)
        return cmd_write(argv[index + 1], argv[index + 2], argv[index + 3]);
    if (strcmp(command, "read") == 0 && count == 4)
        return cmd_read(argv[index + 1], argv[index + 2], argv[index + 3]);
    if (strcmp(command, "info") == 0 && (count == 2 || count == 4))
        return cmd_info(argv[index + 1], count == 4 ? argv[index + 2] : NULL,
                        count == 4 ? argv[index + 3] : NULL);
    return usage();
}
