#include "libname.h"
#include "fs.h"

#include <string.h>

// Read byte by byte, so the host's byte order does not matter.
static u64 read_le(const u8 *p, usize n)
{
	u64 v = 0;
	for (usize i = n; i-- > 0;) {
		v = (v << 8) | p[i];
	}
	return v;
}

// `n` bytes at `off` lie inside the file. Written to survive overflowing offsets.
static bool fits(usize len, u64 off, u64 n)
{
	return off <= len && n <= len - off;
}

// A NUL-terminated string at `off` that ends before `end`, or NULL.
static const char *string_at(const u8 *data, u64 off, u64 end)
{
	if (off >= end) {
		return NULL;
	}
	const u8 *nul = memchr(data + off, '\0', end - off);
	return (nul && nul > data + off) ? (const char *)(data + off) : NULL;
}

#define MH_MAGIC_64 0xfeedfacfu
#define LC_ID_DYLIB 0xdu

static const char *macho_install_name(const u8 *d, usize len)
{
	const usize header = 32;
	if (!fits(len, 0, header) || read_le(d, 4) != MH_MAGIC_64) {
		return NULL;
	}
	u64 ncmds = read_le(d + 16, 4);
	u64 off = header;
	for (u64 i = 0; i < ncmds; ++i) {
		if (!fits(len, off, 8)) {
			return NULL;
		}
		u64 cmd = read_le(d + off, 4), size = read_le(d + off + 4, 4);
		if (size < 8 || !fits(len, off, size)) {
			return NULL;
		}
		// dylib_command: cmd, cmdsize, then the offset of the name within the command.
		if (cmd == LC_ID_DYLIB && size >= 12) {
			return string_at(d, off + read_le(d + off + 8, 4), off + size);
		}
		off += size;
	}
	return NULL;
}

#define PT_LOAD	   1
#define PT_DYNAMIC 2
#define DT_NULL	   0
#define DT_STRTAB  5
#define DT_SONAME  14

// The file offset of virtual address `addr`, through the segment that loads it.
static bool elf_file_offset(const u8 *d, usize len, u64 addr, u64 *out)
{
	u64 phoff = read_le(d + 32, 8), phentsize = read_le(d + 54, 2), phnum = read_le(d + 56, 2);
	for (u64 i = 0; i < phnum; ++i) {
		u64 ph = phoff + i * phentsize;
		if (phentsize < 56 || !fits(len, ph, 56)) {
			return false;
		}
		u64 vaddr = read_le(d + ph + 16, 8), filesz = read_le(d + ph + 32, 8);
		if (read_le(d + ph, 4) == PT_LOAD && addr >= vaddr && addr - vaddr < filesz) {
			*out = read_le(d + ph + 8, 8) + (addr - vaddr);
			return true;
		}
	}
	return false;
}

static const u8 ELF_MAGIC[4] = {0x7f, 'E', 'L', 'F'};

static const char *elf_soname(const u8 *d, usize len)
{
	// e_ident: magic, ELFCLASS64, ELFDATA2LSB.
	if (!fits(len, 0, 64) || memcmp(d, ELF_MAGIC, 4) != 0 || d[4] != 2 || d[5] != 1) {
		return NULL;
	}
	u64 phoff = read_le(d + 32, 8), phentsize = read_le(d + 54, 2), phnum = read_le(d + 56, 2);
	u64 dyn = 0, dyn_size = 0;
	for (u64 i = 0; i < phnum; ++i) {
		u64 ph = phoff + i * phentsize;
		if (phentsize < 56 || !fits(len, ph, 56)) {
			return NULL;
		}
		if (read_le(d + ph, 4) == PT_DYNAMIC) {
			dyn = read_le(d + ph + 8, 8);
			dyn_size = read_le(d + ph + 32, 8);
			break;
		}
	}
	if (!dyn_size || !fits(len, dyn, dyn_size)) {
		return NULL;
	}

	u64 strtab = 0, soname = 0;
	bool has_soname = false;
	for (u64 e = dyn; e + 16 <= dyn + dyn_size; e += 16) {
		u64 tag = read_le(d + e, 8), val = read_le(d + e + 8, 8);
		if (tag == DT_NULL) {
			break;
		}
		if (tag == DT_STRTAB) {
			strtab = val;
		} else if (tag == DT_SONAME) {
			soname = val;
			has_soname = true;
		}
	}
	u64 strtab_off;
	if (!has_soname || !elf_file_offset(d, len, strtab, &strtab_off) ||
		!fits(len, strtab_off, soname)) {
		return NULL;
	}
	return string_at(d, strtab_off + soname, len);
}

Result libname_read(Arena *a, const char *path, const char **out)
{
	char *data;
	usize len;
	Try(fs_read_bytes(a, path, &data, &len));
	const u8 *d = (const u8 *)data;
	const char *name = macho_install_name(d, len);
	*out			 = name ? name : elf_soname(d, len);
	return Ok(NULL);
}
