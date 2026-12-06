/* Host tests for the pure ELF image analyzer (platforms/ps5/payload/elfmap.h). No console, no
 * toolchain: every fixture is a byte array built in the test, the detour_tests.c model. */
#include "elfmap.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
            ++g_fail;                                                  \
        }                                                              \
    } while (0)

/* little-endian stores into the fixture buffer */
static void w16(uint8_t *b, size_t o, uint16_t v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *b, size_t o, uint32_t v) { for (int i = 0; i < 4; i++) b[o + i] = (uint8_t)(v >> (8 * i)); }
static void w64(uint8_t *b, size_t o, uint64_t v) { for (int i = 0; i < 8; i++) b[o + i] = (uint8_t)(v >> (8 * i)); }

/* Elf64 constants used by the fixture. */
#define ET_EXEC 2
#define ET_DYN 3
#define EM_X86_64 62
#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PF_X 1
#define PF_W 2
#define PF_R 4
#define DT_NULL 0
#define DT_PLTRELSZ 2
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_RELAENT 9
#define DT_STRSZ 10
#define DT_SYMENT 11
#define DT_PLTREL 20
#define DT_JMPREL 23
#define DT_INIT_ARRAY 25
#define DT_INIT_ARRAYSZ 27
#define R_X86_64_64 1
#define R_X86_64_GLOB_DAT 6
#define R_X86_64_JUMP_SLOT 7
#define R_X86_64_RELATIVE 8

/* File layout (offset == vaddr inside the R-X segment; the RW segment is non-identity). */
#define O_PHDR 0x40
#define O_DYN 0x200
#define O_SYM 0x300
#define O_STR 0x348
#define O_RELA 0x380
#define O_JMPREL 0x3B0
#define O_INIT 0x3D0
#define RW_OFF 0x400
#define RW_VADDR 0x2000
#define FIXTURE_LEN 0x410

/* Builds the fixture: ET_DYN x86-64 PIE, one R-X PT_LOAD + one RW PT_LOAD, a PT_DYNAMIC, a dynsym
 * (null, defined export "shvi_ps5_runtime_start", undefined import "malloc"), dynstr, a RELA table
 * (one R_X86_64_RELATIVE + one R_X86_64_GLOB_DAT against "malloc") and a JMPREL (one JUMP_SLOT against
 * "malloc"). `e_type` and `rel_off` (the RELATIVE reloc's r_offset) are parameters so a test can inject
 * ET_EXEC or an out-of-span offset. `imp_bind` is the st_info of the "malloc" import symbol
 * (0x12 = GLOBAL|FUNC normally; 0x22 = WEAK|FUNC for the weak-symbol test). Returns FIXTURE_LEN. */
static size_t build_elf(uint8_t *b, uint16_t e_type, uint64_t rel_off, uint8_t imp_bind) {
    memset(b, 0, FIXTURE_LEN);

    /* ELF header */
    b[0] = 0x7F; b[1] = 'E'; b[2] = 'L'; b[3] = 'F';
    b[4] = 2;  /* ELFCLASS64 */
    b[5] = 1;  /* ELFDATA2LSB */
    b[6] = 1;  /* EV_CURRENT */
    w16(b, 16, e_type);
    w16(b, 18, EM_X86_64);
    w32(b, 20, 1);          /* e_version */
    w64(b, 24, 0x100);      /* e_entry */
    w64(b, 32, O_PHDR);     /* e_phoff */
    w64(b, 40, 0);          /* e_shoff (no section headers) */
    w32(b, 48, 0);          /* e_flags */
    w16(b, 52, 64);         /* e_ehsize */
    w16(b, 54, 56);         /* e_phentsize */
    w16(b, 56, 3);          /* e_phnum */
    w16(b, 58, 0);          /* e_shentsize */
    w16(b, 60, 0);          /* e_shnum */
    w16(b, 62, 0);          /* e_shstrndx */

    /* Program headers: p_type,p_flags,p_offset,p_vaddr,p_paddr,p_filesz,p_memsz,p_align */
    size_t p = O_PHDR;
    /* PT_LOAD R-X: file [0,0x400), vaddr [0,0x400) */
    w32(b, p + 0, PT_LOAD); w32(b, p + 4, PF_R | PF_X);
    w64(b, p + 8, 0); w64(b, p + 16, 0); w64(b, p + 24, 0);
    w64(b, p + 32, 0x400); w64(b, p + 40, 0x400); w64(b, p + 48, 0x1000);
    p += 56;
    /* PT_LOAD RW: file [0x400,0x410), vaddr [0x2000,0x2100) (filesz<memsz: a BSS tail) */
    w32(b, p + 0, PT_LOAD); w32(b, p + 4, PF_R | PF_W);
    w64(b, p + 8, RW_OFF); w64(b, p + 16, RW_VADDR); w64(b, p + 24, RW_VADDR);
    w64(b, p + 32, 0x10); w64(b, p + 40, 0x100); w64(b, p + 48, 0x1000);
    p += 56;
    /* PT_DYNAMIC: vaddr == O_DYN (inside the R-X segment, identity mapped) */
    w32(b, p + 0, PT_DYNAMIC); w32(b, p + 4, PF_R | PF_W);
    w64(b, p + 8, O_DYN); w64(b, p + 16, O_DYN); w64(b, p + 24, O_DYN);
    w64(b, p + 32, 0xE0); w64(b, p + 40, 0xE0); w64(b, p + 48, 8);

    /* dynsym: Elf64_Sym = st_name(4) st_info(1) st_other(1) st_shndx(2) st_value(8) st_size(8) = 24 */
    /* sym0: null */
    /* sym1: "shvi_ps5_runtime_start" defined (st_shndx=1), st_value 0x100 */
    size_t s1 = O_SYM + 24;
    w32(b, s1 + 0, 1);      /* st_name -> dynstr index 1 */
    b[s1 + 4] = 0x12;       /* st_info: GLOBAL FUNC */
    w16(b, s1 + 6, 1);      /* st_shndx = 1 (defined) */
    w64(b, s1 + 8, 0x100);  /* st_value */
    /* sym2: "malloc" undefined (st_shndx=0, st_value=0) */
    size_t s2 = O_SYM + 48;
    w32(b, s2 + 0, 24);     /* st_name -> dynstr index 24 */
    b[s2 + 4] = imp_bind;   /* st_info: GLOBAL|FUNC (0x12) or WEAK|FUNC (0x22) */
    w16(b, s2 + 6, 0);      /* st_shndx = SHN_UNDEF */

    /* dynstr: "\0shvi_ps5_runtime_start\0malloc\0" */
    memcpy(b + O_STR + 1, "shvi_ps5_runtime_start", 22);
    memcpy(b + O_STR + 24, "malloc", 6);

    /* RELA: Elf64_Rela = r_offset(8) r_info(8) r_addend(8) = 24 */
    /* entry 0: R_X86_64_RELATIVE, sym 0, addend 0x1234 */
    w64(b, O_RELA + 0, rel_off);
    w64(b, O_RELA + 8, ((uint64_t)0 << 32) | R_X86_64_RELATIVE);
    w64(b, O_RELA + 16, 0x1234);
    /* entry 1: R_X86_64_GLOB_DAT against "malloc" (sym 2) */
    w64(b, O_RELA + 24, RW_VADDR + 8);
    w64(b, O_RELA + 32, ((uint64_t)2 << 32) | R_X86_64_GLOB_DAT);
    w64(b, O_RELA + 40, 0);

    /* JMPREL: one R_X86_64_JUMP_SLOT against "malloc" (sym 2) */
    w64(b, O_JMPREL + 0, RW_VADDR + 16);
    w64(b, O_JMPREL + 8, ((uint64_t)2 << 32) | R_X86_64_JUMP_SLOT);
    w64(b, O_JMPREL + 16, 0);

    /* INIT_ARRAY: two constructor pointers (values are placeholders; a real image relocates them). */
    w64(b, O_INIT + 0, 0x100);
    w64(b, O_INIT + 8, 0x120);

    /* _DYNAMIC: tag(8) val(8) */
    size_t d = O_DYN;
    #define DYN(tag, val) do { w64(b, d, (uint64_t)(tag)); w64(b, d + 8, (uint64_t)(val)); d += 16; } while (0)
    DYN(DT_SYMTAB, O_SYM);
    DYN(DT_SYMENT, 24);
    DYN(DT_STRTAB, O_STR);
    DYN(DT_STRSZ, 31);
    DYN(DT_RELA, O_RELA);
    DYN(DT_RELASZ, 48);
    DYN(DT_RELAENT, 24);
    DYN(DT_JMPREL, O_JMPREL);
    DYN(DT_PLTRELSZ, 24);
    DYN(DT_PLTREL, DT_RELA);
    DYN(DT_INIT_ARRAY, O_INIT);
    DYN(DT_INIT_ARRAYSZ, 16);
    DYN(DT_NULL, 0);
    #undef DYN

    return FIXTURE_LEN;
}

static void test_parse_segments(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, RW_VADDR, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    CHECK(img.nseg == 2);
    CHECK(img.segs[0].vaddr == 0);
    CHECK(img.segs[0].prot == (PROT_READ | PROT_EXEC));
    CHECK(img.segs[1].vaddr == RW_VADDR);
    CHECK(img.segs[1].prot == (PROT_READ | PROT_WRITE));
    CHECK(img.segs[1].filesz == 0x10);
    CHECK(img.segs[1].memsz == 0x100);
    /* span = page-rounded max(vaddr+memsz) = round_up(0x2100) = 0x3000 */
    CHECK(img.span == 0x3000);
}

static void test_reloc_relative(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, RW_VADDR, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    CHECK(shvi_elf_reloc_count(&img) == 3);
    shvi_elf_reloc r;
    CHECK(shvi_elf_reloc_at(&img, b, 0, &r) == 0);
    CHECK(r.type == R_X86_64_RELATIVE);
    CHECK(r.name == NULL);
    CHECK(r.offset == RW_VADDR);
    CHECK(r.addend == 0x1234);
    CHECK(r.weak == 0);
}

static void test_reloc_import(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, RW_VADDR, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    shvi_elf_reloc r;
    /* entry 1: GLOB_DAT against malloc (a normal GLOBAL import -> not weak) */
    CHECK(shvi_elf_reloc_at(&img, b, 1, &r) == 0);
    CHECK(r.type == R_X86_64_GLOB_DAT);
    CHECK(r.name != NULL && strcmp(r.name, "malloc") == 0);
    CHECK(r.weak == 0);
    /* entry 2: JUMP_SLOT against malloc (from JMPREL) */
    CHECK(shvi_elf_reloc_at(&img, b, 2, &r) == 0);
    CHECK(r.type == R_X86_64_JUMP_SLOT);
    CHECK(r.name != NULL && strcmp(r.name, "malloc") == 0);
}

/* A WEAK undefined import (st_info bind == STB_WEAK) is allowed to resolve to 0, so the mapper must
 * not refuse the image over it; reloc_at reports r.weak so callers can treat it as optional. */
static void test_reloc_weak(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, RW_VADDR, 0x22 /* WEAK|FUNC */);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    shvi_elf_reloc r;
    CHECK(shvi_elf_reloc_at(&img, b, 1, &r) == 0);
    CHECK(r.name != NULL && strcmp(r.name, "malloc") == 0);
    CHECK(r.weak == 1);
}

static void test_find_export(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, RW_VADDR, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    CHECK(shvi_elf_find_export(&img, b, "shvi_ps5_runtime_start") == 0x100);
    CHECK(shvi_elf_find_export(&img, b, "malloc") == 0);   /* undefined -> 0 */
    CHECK(shvi_elf_find_export(&img, b, "nonesuch") == 0);
}

static void test_imports_list(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, RW_VADDR, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    const char *names[8] = {0};
    int cnt = shvi_elf_imports(&img, b, names, 8);
    CHECK(cnt == 1);
    CHECK(names[0] != NULL && strcmp(names[0], "malloc") == 0);
}

/* The mod image is C++: its DT_INIT_ARRAY lists static constructors the mapper must run before
 * shvi_ps5_runtime_start, or globals are unconstructed. elfmap exposes the array's vaddr and count. */
static void test_init_array(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, RW_VADDR, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    uint64_t vaddr = 0;
    int count = -1;
    CHECK(shvi_elf_init_array(&img, &vaddr, &count) == 0);
    CHECK(vaddr == O_INIT);
    CHECK(count == 2);
}

static void test_reject_out_of_span(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_DYN, 0x9000 /* past span 0x3000 */, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == 0);
    shvi_elf_reloc r;
    CHECK(shvi_elf_reloc_at(&img, b, 0, &r) == -2);
}

static void test_reject_not_pie(void) {
    uint8_t b[FIXTURE_LEN];
    size_t n = build_elf(b, ET_EXEC, RW_VADDR, 0x12);
    shvi_elf_image img;
    CHECK(shvi_elf_parse(b, n, &img) == -2);
}

int main(void) {
    test_parse_segments();
    test_reloc_relative();
    test_reloc_import();
    test_reloc_weak();
    test_find_export();
    test_imports_list();
    test_init_array();
    test_reject_out_of_span();
    test_reject_not_pie();
    if (g_fail) {
        printf("%d elfmap check(s) failed\n", g_fail);
        return 1;
    }
    printf("ps5 elfmap tests passed\n");
    return 0;
}
