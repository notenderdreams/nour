#include "test.h"
#include "libname.h"
#include "support.h"

#include <stdio.h>
#include <string.h>

static void put_le(u8 *p, u64 v, usize n)
{
	for (usize i = 0; i < n; ++i) {
		p[i] = (u8)(v >> (8 * i));
	}
}

static void write_bytes_file(const char *path, const u8 *data, usize len)
{
	FILE *f = fopen(path, "wb");
	ASSERT_NOT_NULL(f);
	ASSERT_EQ(fwrite(data, 1, len, f), len);
	fclose(f);
}

/* The smallest ELF shared object the loader would read a soname from: a header,
 * a PT_LOAD mapping the file at 0x400000, a PT_DYNAMIC holding DT_STRTAB (by
 * address) and DT_SONAME, and the string table. Built by hand, so the ELF
 * reader is tested on hosts that link Mach-O. */
TEST(Libname, reads_the_soname_of_an_elf_library)
{
	TMPDIR_AUTO(td);
	u8 elf[256] = {0};
	elf[0] = 0x7f;
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2; // ELFCLASS64
	elf[5] = 1; // ELFDATA2LSB
	elf[6] = 1;
	put_le(elf + 32, 64, 8); // e_phoff
	put_le(elf + 54, 56, 2); // e_phentsize
	put_le(elf + 56, 2, 2); // e_phnum

	u8 *load = elf + 64;
	put_le(load, 1, 4); // PT_LOAD
	put_le(load + 8, 0, 8); // p_offset
	put_le(load + 16, 0x400000, 8); // p_vaddr
	put_le(load + 32, 256, 8); // p_filesz

	u8 *dynamic = elf + 120;
	put_le(dynamic, 2, 4); // PT_DYNAMIC
	put_le(dynamic + 8, 176, 8); // p_offset
	put_le(dynamic + 32, 48, 8); // p_filesz

	put_le(elf + 176, 5, 8); // DT_STRTAB
	put_le(elf + 184, 0x400000 + 224, 8);
	put_le(elf + 192, 14, 8); // DT_SONAME
	put_le(elf + 200, 1, 8);
	memcpy(elf + 224, "\0libhello.so.1", 15);

	arena_scratch(a, 1024);
	const char *path = rnstr_path(&a, td.path, "libhello.so", NULL);
	write_bytes_file(path, elf, sizeof(elf));

	const char *name;
	ASSERT_RESULT_OK(libname_read(&a, path, &name));
	ASSERT_STR_EQ(name, "libhello.so.1");

	// Without DT_SONAME it records no name.
	put_le(elf + 192, 0, 16);
	write_bytes_file(path, elf, sizeof(elf));
	ASSERT_RESULT_OK(libname_read(&a, path, &name));
	ASSERT_NULL(name);
}

TEST(Libname, a_file_that_is_no_library_has_no_name)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "libhello.so", "not a library\n");
	arena_scratch(a, 1024);
	const char *name = "unset";
	ASSERT_RESULT_OK(libname_read(&a, rnstr_path(&a, td.path, "libhello.so", NULL), &name));
	ASSERT_NULL(name);
}
