#ifndef BAOS_BOOT_ACPI_H
#define BAOS_BOOT_ACPI_H

#include <stdint.h>

/* RSDP / XSDT / RSDT / FADT 最小定义(boot 与 kernel 共用)
 * 注意:FADT 在 ACPI 2.0+ 中 x_firmware_ctrl 与 x_dsdt 为 64 位,
 * 错用 32 位会使后续所有扩展字段偏移 8 字节。 */

typedef struct __attribute__((packed)) {
    char     sig[8];                /* "RSD PTR " */
    uint8_t  checksum;
    char     oemid[6];
    uint8_t  revision;
    uint32_t rsdt_addr;
    uint32_t length;                /* ACPI 2.0+ */
    uint64_t xsdt_addr;
    uint8_t  ext_checksum;
    uint8_t  reserved[3];
} acpi_rsdp_t;

typedef struct __attribute__((packed)) {
    char     sig[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oemid[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} acpi_sdt_header_t;

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header;
    uint32_t          entries[];    /* RSDT: 32 位地址数组 */
} acpi_rsdt_t;

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header;
    uint64_t          entries[];    /* XSDT: 64 位地址数组 */
} acpi_xsdt_t;

typedef struct __attribute__((packed)) {
    acpi_sdt_header_t header;
    uint32_t firmware_ctrl;
    uint32_t dsdt;
    uint8_t  reserved0;
    uint8_t  preferred_pm_profile;
    uint16_t sci_int;
    uint32_t smi_cmd;
    uint8_t  acpi_enable;
    uint8_t  acpi_disable;
    uint8_t  s4bios_req;
    uint8_t  pstate_cnt;
    uint32_t pm1a_evt_blk;
    uint32_t pm1b_evt_blk;
    uint32_t pm1a_cnt_blk;
    uint32_t pm1b_cnt_blk;
    uint32_t pm2_cnt_blk;
    uint32_t pm_tmr_blk;
    uint32_t gpe0_blk;
    uint32_t gpe1_blk;
    uint8_t  pm1_evt_len;
    uint8_t  pm1_cnt_len;
    uint8_t  pm2_cnt_len;
    uint8_t  pm_tmr_len;
    uint8_t  gpe0_len;
    uint8_t  gpe1_len;
    uint8_t  gpe1_base;
    uint8_t  cst_cnt;
    uint16_t p_lvl2_lat;
    uint16_t p_lvl3_lat;
    uint16_t flush_size;
    uint16_t flush_stride;
    uint8_t  duty_offset;
    uint8_t  duty_width;
    uint8_t  day_alrm;
    uint8_t  mon_alrm;
    uint8_t  century;
    uint16_t iapc_boot_arch;         /* IA-PC Boot Architecture Flags */
    uint8_t  reserved1;
    uint32_t flags;
    uint8_t  reset_reg[12];          /* Generic Address Structure */
    uint8_t  reset_value;
    uint16_t arm_boot_arch;
    uint8_t  minor_version;
    uint64_t x_firmware_ctrl;        /* ACPI 2.0+ 64 位扩展字段 */
    uint64_t x_dsdt;
    uint8_t  x_pm1a_evt_blk[12];
    uint8_t  x_pm1b_evt_blk[12];
    uint8_t  x_pm1a_cnt_blk[12];
    uint8_t  x_pm1b_cnt_blk[12];
    uint8_t  x_pm2_cnt_blk[12];
    uint8_t  x_pm_tmr_blk[12];
    uint8_t  x_gpe0_blk[12];
    uint8_t  x_gpe1_blk[12];
} acpi_fadt_t;

/* FADT 是固件提供的二进制布局，字段偏移错误会让后续地址全部错位。 */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(__builtin_offsetof(acpi_fadt_t, iapc_boot_arch) == 109,
               "ACPI FADT iapc_boot_arch offset mismatch");
_Static_assert(__builtin_offsetof(acpi_fadt_t, flags) == 112,
               "ACPI FADT flags offset mismatch");
_Static_assert(sizeof(acpi_fadt_t) == 244,
               "ACPI FADT layout size mismatch");
#endif

/* FADT.flags bit 8: 1 = PM Timer 为 32 位计数器, 0 = 24 位 */
#define ACPI_FADT_TMR_VAL_EXT   (1U << 8)
/* PM1a_CNT 寄存器位 */
#define ACPI_PM1_SLP_EN         (1U << 13)
/* PM1_CNT 类型 A/B 偏移:FADT.pm1_cnt_len 通常为 4(16 位 A + 16 位 B),
 * 若 pm1_cnt_len == 2 则只有 PM1a */

static inline int acpi_checksum_ok(const void *ptr, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)ptr;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++) sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}

static inline int acpi_sdt_header_ok(const acpi_sdt_header_t *table)
{
    if (!table || table->length < sizeof(acpi_sdt_header_t) ||
        table->length > 0x100000U)
        return 0;
    return acpi_checksum_ok(table, table->length);
}

static inline int acpi_sig_eq(const char *a, const char *b)
{
    return a[0] == b[0] && a[1] == b[1] &&
           a[2] == b[2] && a[3] == b[3];
}

static inline const acpi_sdt_header_t *acpi_find_table(uint64_t rsdp_addr, const char sig[4])
{
    if (!rsdp_addr || rsdp_addr > 0xFFFFFFFFULL) return NULL;
    const acpi_rsdp_t *rsdp = (const acpi_rsdp_t *)(uintptr_t)rsdp_addr;
    if (!acpi_checksum_ok(rsdp, 20)) return NULL;
    if (rsdp->revision >= 2 && rsdp->length >= sizeof(acpi_rsdp_t) &&
        rsdp->length <= 0x100000U && acpi_checksum_ok(rsdp, rsdp->length) &&
        rsdp->xsdt_addr && rsdp->xsdt_addr <= 0xFFFFFFFFULL) {
        const acpi_xsdt_t *xsdt = (const acpi_xsdt_t *)(uintptr_t)rsdp->xsdt_addr;
        if (acpi_sig_eq(xsdt->header.sig, "XSDT") &&
            acpi_sdt_header_ok(&xsdt->header)) {
            uint64_t count = (xsdt->header.length - sizeof(acpi_sdt_header_t)) / 8;
            for (uint64_t i = 0; i < count; i++) {
                uint64_t addr = xsdt->entries[i];
                if (!addr || addr > 0xFFFFFFFFULL) continue;
                const acpi_sdt_header_t *t = (const acpi_sdt_header_t *)(uintptr_t)addr;
                if (acpi_sig_eq(t->sig, sig) && acpi_sdt_header_ok(t))
                    return t;
            }
        }
    }
    if (rsdp->rsdt_addr) {
        const acpi_rsdt_t *rsdt = (const acpi_rsdt_t *)(uintptr_t)rsdp->rsdt_addr;
        if (acpi_sig_eq(rsdt->header.sig, "RSDT") &&
            acpi_sdt_header_ok(&rsdt->header)) {
            uint32_t count = (rsdt->header.length - sizeof(acpi_sdt_header_t)) / 4;
            for (uint32_t i = 0; i < count; i++) {
                uint32_t addr = rsdt->entries[i];
                if (!addr) continue;
                const acpi_sdt_header_t *t = (const acpi_sdt_header_t *)(uintptr_t)addr;
                if (acpi_sig_eq(t->sig, sig) && acpi_sdt_header_ok(t))
                    return t;
            }
        }
    }
    return NULL;
}

#endif /* BAOS_BOOT_ACPI_H */
