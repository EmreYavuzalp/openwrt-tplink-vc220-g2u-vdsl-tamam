// SPDX-License-Identifier: GPL-2.0-only
/*
 * ecnt_dmt_repatch.c - Zero-blob runtime extractor & ELF32-MSB MIPS repatcher
 * for EcoNet EN751221/EN751627 factory tc3162_dmt.ko VDSL2/ADSL2+ PHY modules.
 *
 * Subcommands:
 *   extract <mtd_or_file> <out_raw_ko>
 *       Scans <mtd_or_file> for a SquashFS 4.0 (LZMA1 or XZ) image containing
 *       lib/modules/[<kver>/]tc3162_dmt.ko and extracts ONLY that single file
 *       using liblzma with <1 MiB RAM footprint.
 *
 *   repatch <raw_ko> <tmpl_ko> <out_618_ko>
 *       Patches PF_NOFREEZE offset (0x0c->0x10), stubs 20 RTS log functions,
 *       retargets kernel ABI & delay symbols to ecnt_shim_*, drops stale
 *       __versions/.pdr sections, and transplants .modinfo +
 *       .gnu.linkonce.this_module + init/exit reloc offsets from <tmpl_ko>.
 *
 *   check-vermagic <ko> <uname_r>
 *       Returns 0 if <ko>'s .modinfo vermagic starts with "<uname_r> ".
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <lzma.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* --------------------------------------------------------------------------
 * Endian helpers
 * -------------------------------------------------------------------------- */

static inline uint16_t rd16le(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd32le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t rd64le(const uint8_t *p)
{
	return (uint64_t)rd32le(p) | ((uint64_t)rd32le(p + 4) << 32);
}

static inline uint16_t rd16be(const uint8_t *p)
{
	return ((uint16_t)p[0] << 8) | (uint16_t)p[1];
}

static inline uint32_t rd32be(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void wr16be(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xff);
}

static inline void wr32be(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)((v >> 16) & 0xff);
	p[2] = (uint8_t)((v >> 8) & 0xff);
	p[3] = (uint8_t)(v & 0xff);
}

static ssize_t pread_all(int fd, void *buf, size_t len, uint64_t off)
{
	uint8_t *p = buf;
	size_t done = 0;

	while (done < len) {
		ssize_t n = pread(fd, p + done, len - done, (off_t)(off + done));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			break;
		done += (size_t)n;
	}
	return (ssize_t)done;
}

static int write_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = buf;
	size_t done = 0;

	while (done < len) {
		ssize_t n = write(fd, p + done, len - done);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		done += (size_t)n;
	}
	return 0;
}

static uint8_t *read_file_all(const char *path, size_t *out_len)
{
	int fd = open(path, O_RDONLY);
	struct stat st;
	uint8_t *buf;

	if (fd < 0) {
		fprintf(stderr, "error: open(%s): %s\n", path, strerror(errno));
		return NULL;
	}
	if (fstat(fd, &st) < 0 || st.st_size <= 0) {
		fprintf(stderr, "error: stat(%s) failed or empty\n", path);
		close(fd);
		return NULL;
	}
	buf = malloc((size_t)st.st_size);
	if (!buf) {
		close(fd);
		return NULL;
	}
	if (pread_all(fd, buf, (size_t)st.st_size, 0) != (ssize_t)st.st_size) {
		fprintf(stderr, "error: short read on %s\n", path);
		free(buf);
		close(fd);
		return NULL;
	}
	close(fd);
	*out_len = (size_t)st.st_size;
	return buf;
}

/* ==========================================================================
 * PART A: Minimal SquashFS 4.0 Single-File Extractor (LZMA1 + XZ)
 * ========================================================================== */

#define SQFS_MAGIC          0x73717368U /* "hsqs" LE */
#define SQFS_COMP_LZMA      2
#define SQFS_COMP_XZ        4
#define SQFS_META_SIZE      8192
#define SQFS_INODE_DIR      1
#define SQFS_INODE_REG      2
#define SQFS_INODE_LDIR     8
#define SQFS_INODE_LREG     9

struct sqfs_ctx {
	int fd;
	uint64_t base_off;
	uint32_t block_size;
	uint16_t comp;
	uint64_t root_inode;
	uint64_t inode_table_start;
	uint64_t dir_table_start;
	uint64_t frag_table_start;
	uint32_t fragments;
	/* Single metadata block cache */
	bool cache_valid;
	uint64_t cache_abs_off;
	uint64_t cache_next_abs_off;
	size_t cache_len;
	uint8_t cache_buf[SQFS_META_SIZE];
};

static int sqfs_decompress(uint16_t comp, const uint8_t *in, size_t in_len,
			   uint8_t *out, size_t out_cap, size_t *out_len)
{
	lzma_stream strm = LZMA_STREAM_INIT;
	lzma_ret ret;

	if (comp == SQFS_COMP_LZMA) {
		ret = lzma_alone_decoder(&strm, UINT64_MAX);
	} else if (comp == SQFS_COMP_XZ) {
		ret = lzma_stream_decoder(&strm, UINT64_MAX, 0);
	} else {
		fprintf(stderr, "error: unsupported SquashFS compression %u\n", comp);
		return -1;
	}
	if (ret != LZMA_OK) {
		fprintf(stderr, "error: lzma init failed (%d)\n", ret);
		return -1;
	}

	strm.next_in = in;
	strm.avail_in = in_len;
	strm.next_out = out;
	strm.avail_out = out_cap;

	ret = lzma_code(&strm, LZMA_FINISH);
	*out_len = out_cap - strm.avail_out;
	lzma_end(&strm);

	/*
	 * Note: lzma_alone_decoder may return LZMA_OK when input had an exact
	 * uncompressed size or stream end; accept LZMA_STREAM_END and LZMA_OK
	 * with avail_in == 0.
	 */
	if (ret != LZMA_STREAM_END && !(ret == LZMA_OK && strm.avail_in == 0)) {
		fprintf(stderr, "error: lzma decode failed (%d, in_rem=%zu, out=%zu)\n",
			ret, strm.avail_in, *out_len);
		return -1;
	}
	return 0;
}

static int sqfs_load_meta_block(struct sqfs_ctx *ctx, uint64_t abs_off)
{
	uint8_t hdr[2];
	uint16_t hval;
	size_t csize;
	bool uncomp;

	if (ctx->cache_valid && ctx->cache_abs_off == abs_off)
		return 0;

	if (pread_all(ctx->fd, hdr, 2, abs_off) != 2)
		return -1;
	hval = rd16le(hdr);
	csize = (size_t)(hval & 0x7fffU);
	uncomp = (hval & 0x8000U) != 0;
	if (csize == 0 || csize > SQFS_META_SIZE)
		return -1;

	if (uncomp) {
		if (pread_all(ctx->fd, ctx->cache_buf, csize, abs_off + 2) != (ssize_t)csize)
			return -1;
		ctx->cache_len = csize;
	} else {
		uint8_t cbuf[SQFS_META_SIZE];
		if (pread_all(ctx->fd, cbuf, csize, abs_off + 2) != (ssize_t)csize)
			return -1;
		if (sqfs_decompress(ctx->comp, cbuf, csize, ctx->cache_buf,
				    SQFS_META_SIZE, &ctx->cache_len) < 0)
			return -1;
	}

	ctx->cache_valid = true;
	ctx->cache_abs_off = abs_off;
	ctx->cache_next_abs_off = abs_off + 2 + csize;
	return 0;
}

struct meta_cursor {
	uint64_t abs_blk_off;
	size_t in_blk_off;
};

static int sqfs_meta_read(struct sqfs_ctx *ctx, struct meta_cursor *cur,
			  void *dst, size_t len)
{
	uint8_t *out = dst;
	size_t done = 0;

	while (done < len) {
		size_t avail, chunk;

		if (sqfs_load_meta_block(ctx, cur->abs_blk_off) < 0)
			return -1;
		if (cur->in_blk_off >= ctx->cache_len) {
			cur->abs_blk_off = ctx->cache_next_abs_off;
			cur->in_blk_off = 0;
			continue;
		}
		avail = ctx->cache_len - cur->in_blk_off;
		chunk = (len - done < avail) ? (len - done) : avail;
		memcpy(out + done, ctx->cache_buf + cur->in_blk_off, chunk);
		done += chunk;
		cur->in_blk_off += chunk;
		if (cur->in_blk_off >= ctx->cache_len) {
			cur->abs_blk_off = ctx->cache_next_abs_off;
			cur->in_blk_off = 0;
		}
	}
	return 0;
}

static int sqfs_read_dir_info(struct sqfs_ctx *ctx, uint64_t inode_ref,
			      uint32_t *dir_start_blk, uint16_t *dir_off,
			      uint32_t *dir_size)
{
	struct meta_cursor cur;
	uint8_t buf[40];
	uint16_t itype;

	cur.abs_blk_off = ctx->base_off + ctx->inode_table_start + (inode_ref >> 16);
	cur.in_blk_off = (size_t)(inode_ref & 0xffffU);

	if (sqfs_meta_read(ctx, &cur, buf, 16) < 0)
		return -1;
	itype = rd16le(buf);

	if (itype == SQFS_INODE_DIR) {
		if (sqfs_meta_read(ctx, &cur, buf + 16, 16) < 0)
			return -1;
		*dir_start_blk = rd32le(buf + 16);
		*dir_size = rd16le(buf + 24);
		*dir_off = rd16le(buf + 26);
		return 0;
	}
	if (itype == SQFS_INODE_LDIR) {
		if (sqfs_meta_read(ctx, &cur, buf + 16, 24) < 0)
			return -1;
		*dir_size = rd32le(buf + 20);
		*dir_start_blk = rd32le(buf + 24);
		*dir_off = rd16le(buf + 34);
		return 0;
	}
	return -1;
}

typedef int (*dir_cb_t)(struct sqfs_ctx *ctx, const char *name,
			uint16_t type, uint64_t child_ref, void *arg);

static int sqfs_dir_foreach(struct sqfs_ctx *ctx, uint64_t dir_ref,
			    dir_cb_t cb, void *arg)
{
	uint32_t start_blk = 0, fsize = 0, remaining;
	uint16_t off = 0;
	struct meta_cursor cur;

	if (sqfs_read_dir_info(ctx, dir_ref, &start_blk, &off, &fsize) < 0)
		return -1;
	if (fsize < 3)
		return 0;
	remaining = fsize - 3;

	cur.abs_blk_off = ctx->base_off + ctx->dir_table_start + start_blk;
	cur.in_blk_off = off;

	while (remaining >= 12) {
		uint8_t dhdr[12];
		uint32_t count, hdr_start, i;

		if (sqfs_meta_read(ctx, &cur, dhdr, 12) < 0)
			return -1;
		remaining -= 12;
		count = rd32le(dhdr) + 1;
		hdr_start = rd32le(dhdr + 4);
		if (count > 256)
			return -1;

		for (i = 0; i < count; i++) {
			uint8_t ent[8];
			char name[257];
			uint16_t e_off, e_type, nlen;
			uint64_t cref;
			int r;

			if (remaining < 8)
				return -1;
			if (sqfs_meta_read(ctx, &cur, ent, 8) < 0)
				return -1;
			remaining -= 8;

			e_off = rd16le(ent);
			e_type = rd16le(ent + 4);
			nlen = rd16le(ent + 6) + 1;
			if (nlen > 256 || remaining < nlen)
				return -1;
			if (sqfs_meta_read(ctx, &cur, name, nlen) < 0)
				return -1;
			remaining -= nlen;
			name[nlen] = '\0';

			cref = ((uint64_t)hdr_start << 16) | (uint64_t)e_off;
			r = cb(ctx, name, e_type, cref, arg);
			if (r != 0)
				return r;
		}
	}
	return 0;
}

struct lookup_req {
	const char *want;
	bool found;
	uint16_t type;
	uint64_t ref;
};

static int lookup_cb(struct sqfs_ctx *ctx, const char *name,
		     uint16_t type, uint64_t child_ref, void *arg)
{
	struct lookup_req *req = arg;
	(void)ctx;

	if (strcmp(name, req->want) == 0) {
		req->found = true;
		req->type = type;
		req->ref = child_ref;
		return 1;
	}
	return 0;
}

static bool sqfs_lookup(struct sqfs_ctx *ctx, uint64_t dir_ref,
			const char *name, uint16_t *out_type, uint64_t *out_ref)
{
	struct lookup_req req = { .want = name, .found = false };

	if (sqfs_dir_foreach(ctx, dir_ref, lookup_cb, &req) < 0)
		return false;
	if (req.found) {
		if (out_type)
			*out_type = req.type;
		if (out_ref)
			*out_ref = req.ref;
	}
	return req.found;
}

struct dmt_search_req {
	bool found;
	uint64_t ref;
	char found_path[320];
};

static int modules_subdir_cb(struct sqfs_ctx *ctx, const char *name,
			     uint16_t type, uint64_t child_ref, void *arg)
{
	struct dmt_search_req *req = arg;
	uint16_t ft = 0;
	uint64_t fref = 0;

	if ((type == SQFS_INODE_REG || type == SQFS_INODE_LREG) &&
	    strcmp(name, "tc3162_dmt.ko") == 0) {
		req->found = true;
		req->ref = child_ref;
		snprintf(req->found_path, sizeof(req->found_path),
			 "lib/modules/%s", name);
		return 1;
	}
	if (type == SQFS_INODE_DIR || type == SQFS_INODE_LDIR) {
		if (sqfs_lookup(ctx, child_ref, "tc3162_dmt.ko", &ft, &fref) &&
		    (ft == SQFS_INODE_REG || ft == SQFS_INODE_LREG)) {
			req->found = true;
			req->ref = fref;
			snprintf(req->found_path, sizeof(req->found_path),
				 "lib/modules/%s/tc3162_dmt.ko", name);
			return 1;
		}
	}
	return 0;
}

static int sqfs_extract_file(struct sqfs_ctx *ctx, uint64_t file_ref,
			     const char *out_path)
{
	struct meta_cursor cur;
	uint8_t ibuf[56];
	uint16_t itype;
	uint64_t blocks_start, file_size;
	uint32_t frag_idx, frag_off, num_blocks, i;
	uint32_t *blk_sizes = NULL;
	uint8_t *cbuf = NULL, *obuf = NULL;
	char tmp_path[512];
	int out_fd = -1;
	uint64_t cur_data_off, written = 0;
	int ret = -1;

	cur.abs_blk_off = ctx->base_off + ctx->inode_table_start + (file_ref >> 16);
	cur.in_blk_off = (size_t)(file_ref & 0xffffU);

	if (sqfs_meta_read(ctx, &cur, ibuf, 16) < 0)
		return -1;
	itype = rd16le(ibuf);
	if (itype == SQFS_INODE_REG) {
		if (sqfs_meta_read(ctx, &cur, ibuf + 16, 16) < 0)
			return -1;
		blocks_start = rd32le(ibuf + 16);
		frag_idx = rd32le(ibuf + 20);
		frag_off = rd32le(ibuf + 24);
		file_size = rd32le(ibuf + 28);
	} else if (itype == SQFS_INODE_LREG) {
		if (sqfs_meta_read(ctx, &cur, ibuf + 16, 40) < 0)
			return -1;
		blocks_start = rd64le(ibuf + 16);
		file_size = rd64le(ibuf + 24);
		frag_idx = rd32le(ibuf + 44);
		frag_off = rd32le(ibuf + 48);
	} else {
		fprintf(stderr, "error: unexpected inode type %u\n", itype);
		return -1;
	}

	if (file_size == 0 || file_size > 16 * 1024 * 1024ULL) {
		fprintf(stderr, "error: implausible file_size %" PRIu64 "\n", file_size);
		return -1;
	}

	if (frag_idx == 0xffffffffU)
		num_blocks = (uint32_t)((file_size + ctx->block_size - 1) / ctx->block_size);
	else
		num_blocks = (uint32_t)(file_size / ctx->block_size);

	blk_sizes = calloc(num_blocks ? num_blocks : 1, sizeof(uint32_t));
	cbuf = malloc(ctx->block_size);
	obuf = malloc(ctx->block_size);
	if (!blk_sizes || !cbuf || !obuf)
		goto out;

	for (i = 0; i < num_blocks; i++) {
		uint8_t b4[4];
		if (sqfs_meta_read(ctx, &cur, b4, 4) < 0)
			goto out;
		blk_sizes[i] = rd32le(b4);
	}

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", out_path);
	out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out_fd < 0) {
		fprintf(stderr, "error: open(%s): %s\n", tmp_path, strerror(errno));
		goto out;
	}

	cur_data_off = ctx->base_off + blocks_start;
	for (i = 0; i < num_blocks; i++) {
		uint32_t bs = blk_sizes[i];
		uint32_t csize = bs & 0x00ffffffU;
		bool uncomp = (bs & 0x01000000U) != 0;
		size_t expect = (file_size - written < ctx->block_size) ?
				(size_t)(file_size - written) : ctx->block_size;

		if (csize == 0) {
			memset(obuf, 0, expect);
			if (write_all(out_fd, obuf, expect) < 0)
				goto out;
		} else {
			if (csize > ctx->block_size)
				goto out;
			if (pread_all(ctx->fd, cbuf, csize, cur_data_off) != (ssize_t)csize)
				goto out;
			cur_data_off += csize;
			if (uncomp) {
				if (csize < expect)
					goto out;
				if (write_all(out_fd, cbuf, expect) < 0)
					goto out;
			} else {
				size_t dlen = 0;
				if (sqfs_decompress(ctx->comp, cbuf, csize, obuf,
						    ctx->block_size, &dlen) < 0)
					goto out;
				if (dlen < expect)
					goto out;
				if (write_all(out_fd, obuf, expect) < 0)
					goto out;
			}
		}
		written += expect;
	}

	if (frag_idx != 0xffffffffU && written < file_size) {
		uint32_t tbl_idx = frag_idx / 512U;
		uint32_t ent_idx = frag_idx % 512U;
		uint8_t ptr8[8], fent[16];
		uint64_t frag_meta_off, fstart;
		uint32_t fsize_raw, fcsize;
		bool funcomp;
		size_t rem = (size_t)(file_size - written);
		struct meta_cursor fcur;

		if (pread_all(ctx->fd, ptr8, 8,
			      ctx->base_off + ctx->frag_table_start + (uint64_t)tbl_idx * 8) != 8)
			goto out;
		frag_meta_off = rd64le(ptr8);
		fcur.abs_blk_off = ctx->base_off + frag_meta_off;
		fcur.in_blk_off = (size_t)ent_idx * 16;
		if (sqfs_meta_read(ctx, &fcur, fent, 16) < 0)
			goto out;

		fstart = rd64le(fent);
		fsize_raw = rd32le(fent + 8);
		fcsize = fsize_raw & 0x00ffffffU;
		funcomp = (fsize_raw & 0x01000000U) != 0;
		if (fcsize == 0 || fcsize > ctx->block_size)
			goto out;
		if (pread_all(ctx->fd, cbuf, fcsize, ctx->base_off + fstart) != (ssize_t)fcsize)
			goto out;

		if (funcomp) {
			if (frag_off + rem > fcsize)
				goto out;
			if (write_all(out_fd, cbuf + frag_off, rem) < 0)
				goto out;
		} else {
			size_t dlen = 0;
			if (sqfs_decompress(ctx->comp, cbuf, fcsize, obuf,
					    ctx->block_size, &dlen) < 0)
				goto out;
			if (frag_off + rem > dlen)
				goto out;
			if (write_all(out_fd, obuf + frag_off, rem) < 0)
				goto out;
		}
		written += rem;
	}

	if (fsync(out_fd) < 0)
		goto out;
	close(out_fd);
	out_fd = -1;
	if (rename(tmp_path, out_path) < 0) {
		fprintf(stderr, "error: rename(%s -> %s): %s\n",
			tmp_path, out_path, strerror(errno));
		unlink(tmp_path);
		goto out;
	}

	fprintf(stderr, "extracted %" PRIu64 " bytes -> %s\n", written, out_path);
	ret = 0;

out:
	if (out_fd >= 0) {
		close(out_fd);
		unlink(tmp_path);
	}
	free(blk_sizes);
	free(cbuf);
	free(obuf);
	return ret;
}

static bool try_sqfs_at(int fd, uint64_t off, const char *out_path)
{
	uint8_t sb[96];
	struct sqfs_ctx ctx;
	uint16_t maj, min, blk_log, comp, type;
	uint32_t blk_sz;
	uint64_t lib_ref = 0, mod_ref = 0;
	struct dmt_search_req sreq;

	if (pread_all(fd, sb, 96, off) != 96)
		return false;
	if (rd32le(sb) != SQFS_MAGIC)
		return false;

	blk_sz = rd32le(sb + 12);
	comp = rd16le(sb + 20);
	blk_log = rd16le(sb + 22);
	maj = rd16le(sb + 28);
	min = rd16le(sb + 30);

	if (maj != 4 || min != 0)
		return false;
	if (comp != SQFS_COMP_LZMA && comp != SQFS_COMP_XZ)
		return false;
	if (blk_log < 12 || blk_log > 20 || (1U << blk_log) != blk_sz)
		return false;

	memset(&ctx, 0, sizeof(ctx));
	ctx.fd = fd;
	ctx.base_off = off;
	ctx.block_size = blk_sz;
	ctx.comp = comp;
	ctx.fragments = rd32le(sb + 16);
	ctx.root_inode = rd64le(sb + 32);
	ctx.inode_table_start = rd64le(sb + 64);
	ctx.dir_table_start = rd64le(sb + 72);
	ctx.frag_table_start = rd64le(sb + 80);

	if (ctx.inode_table_start == 0 || ctx.dir_table_start <= ctx.inode_table_start)
		return false;

	if (!sqfs_lookup(&ctx, ctx.root_inode, "lib", &type, &lib_ref))
		return false;
	if (!sqfs_lookup(&ctx, lib_ref, "modules", &type, &mod_ref))
		return false;

	memset(&sreq, 0, sizeof(sreq));
	sqfs_dir_foreach(&ctx, mod_ref, modules_subdir_cb, &sreq);
	if (!sreq.found)
		return false;

	fprintf(stderr, "found SquashFS v4.0 (%s) @ 0x%" PRIx64 ": %s\n",
		comp == SQFS_COMP_LZMA ? "lzma" : "xz", off, sreq.found_path);
	return sqfs_extract_file(&ctx, sreq.ref, out_path) == 0;
}

static int cmd_extract(const char *src_path, const char *out_path)
{
	int fd = open(src_path, O_RDONLY);
	const size_t chunk_sz = 65536;
	uint8_t *buf;
	uint64_t pos = 0;
	const uint64_t max_scan = 48ULL * 1024 * 1024;

	if (fd < 0) {
		fprintf(stderr, "error: open(%s): %s\n", src_path, strerror(errno));
		return 1;
	}

	buf = malloc(chunk_sz);
	if (!buf) {
		close(fd);
		return 1;
	}

	while (pos < max_scan) {
		ssize_t n = pread_all(fd, buf, chunk_sz, pos);
		size_t i;

		if (n < 96)
			break;
		for (i = 0; i + 4 <= (size_t)n; i += 4) {
			if (buf[i] == 'h' && buf[i + 1] == 's' &&
			    buf[i + 2] == 'q' && buf[i + 3] == 's') {
				if (try_sqfs_at(fd, pos + i, out_path)) {
					free(buf);
					close(fd);
					return 0;
				}
			}
		}
		pos += (uint64_t)n;
	}

	fprintf(stderr, "error: tc3162_dmt.ko not found in any SquashFS inside %s\n",
		src_path);
	free(buf);
	close(fd);
	return 1;
}

/* ==========================================================================
 * PART B: ELF32-MSB MIPS Module Repatcher
 * ========================================================================== */

#define SHT_NULL       0
#define SHT_PROGBITS   1
#define SHT_SYMTAB     2
#define SHT_STRTAB     3
#define SHT_REL        9
#define STB_LOCAL      0
#define STB_GLOBAL     1
#define R_MIPS_32      2

struct sym_rename {
	const char *old_name;
	const char *new_name;
};

static const struct sym_rename g_sym_renames[] = {
	{ "__kmalloc",                       "ecnt_shim_kmalloc" },
	{ "kfree",                           "ecnt_shim_kfree" },
	{ "_raw_spin_lock_irqsave",          "ecnt_shim_spin_lock_irqsave" },
	{ "_raw_spin_unlock_irqrestore",     "ecnt_shim_spin_unlock_irqrestore" },
	{ "kthread_create",                  "ecnt_shim_kthread_create" },
	{ "kthread_create_on_node",          "ecnt_shim_kthread_create_on_node" },
	{ "kthread_should_stop",             "ecnt_shim_kthread_should_stop" },
	{ "set_user_nice",                   "ecnt_shim_set_user_nice" },
	{ "wake_up_process",                 "ecnt_shim_wake_up_process" },
	{ "schedule",                        "ecnt_shim_schedule" },
	{ "schedule_timeout",                "ecnt_shim_schedule_timeout" },
	{ "schedule_timeout_interruptible",  "ecnt_shim_schedule_timeout_interruptible" },
	{ "tasklet_init",                    "ecnt_shim_tasklet_init" },
	{ "__tasklet_hi_schedule",           "ecnt_shim_tasklet_hi_schedule" },
	{ "request_threaded_irq",            "ecnt_shim_request_threaded_irq" },
	{ "free_irq",                        "ecnt_shim_free_irq" },
	{ "dev_alloc_skb",                   "ecnt_shim_dev_alloc_skb" },
	{ "__netdev_alloc_skb",              "ecnt_shim___netdev_alloc_skb" },
	{ "create_proc_entry",               "ecnt_shim_create_proc_entry" },
	{ "proc_create_data",                "ecnt_shim_proc_create_data" },
	{ "remove_proc_entry",               "ecnt_shim_remove_proc_entry" },
	{ "random32",                        "ecnt_shim_random32" },
	{ "prandom_u32",                     "ecnt_shim_prandom_u32" },
	{ "__ECNT_HOOK",                     "ecnt_shim___ECNT_HOOK" },
	{ "printk",                          "ecnt_shim_printk" },
	{ "consume_skb",                     "ecnt_shim_consume_skb" },
	{ "_ctype",                          "ecnt_shim_ctype" },
	{ "prom_printf",                     "ecnt_shim_prom_printf" },
	{ "uartMacPutchar",                  "ecnt_shim_uartMacPutchar" },
	{ "GetIpAddr",                       "ecnt_shim_GetIpAddr" },
	{ "GetMacAddr",                      "ecnt_shim_GetMacAddr" },
	{ "macSend",                         "ecnt_shim_macSend" },
	{ "Cmds",                            "ecnt_shim_Cmds" },
	{ "TCConsole",                       "ecnt_shim_TCConsole" },
	{ "cmd_reg_add",                     "ecnt_shim_cmd_reg_add" },
	{ "cmdparse",                        "ecnt_shim_cmdparse" },
	{ "subcmd",                          "ecnt_shim_subcmd" },
	{ "delay1ms",                        "ecnt_shim_delay1ms" },
	{ "delayDmtSymbols",                 "ecnt_shim_delayDmtSymbols" },
	{ "linux_pause",                     "ecnt_shim_linux_pause" },
};

static const char * const g_rts_stubs[] = {
	"Vdsl2RtsLogRPmdMsg",
	"Vdsl2RtsLogOPmdMsg",
	"Vdsl2RtsLogPhase1Msg",
	"Vdsl2RtsLogTeqTimeDomainPattern",
	"Vdsl2RtsLogTeqPattern",
	"Vdsl2RtsLogSTSnrSnrm",
	"Vdsl2RtsLogSignalPwr",
	"Vdsl2RtsLogErrPwr",
	"Vdsl2RtsLogPhase3Msg",
	"Adsl2RtsLogMsg4",
	"Adsl2RtsLogErrPwr",
	"Adsl2RtsLogNoise",
	"Adsl2RtsLogTeqPattern",
	"Adsl2RtsLogReverbTeqPattern",
	"Adsl2RtsLogReverbPattern",
	"Adsl2RtsLogQuietBeforeTeq",
	"Adsl1RtsInitbngRec",
	"Adsl1RtsCrvb2FFTSig2",
	"Adsl1RtsCrvb2FFTSig",
	"Adsl1RtsB1Rec",
};

#define NUM_RTS_STUBS (sizeof(g_rts_stubs) / sizeof(g_rts_stubs[0]))

static const char *lookup_rename(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof(g_sym_renames) / sizeof(g_sym_renames[0]); i++) {
		if (strcmp(name, g_sym_renames[i].old_name) == 0)
			return g_sym_renames[i].new_name;
	}
	return name;
}

static int find_rts_stub_idx(const char *name)
{
	size_t i;

	for (i = 0; i < NUM_RTS_STUBS; i++) {
		if (strcmp(name, g_rts_stubs[i]) == 0)
			return (int)i;
	}
	return -1;
}

static bool is_undef_override(const char *name)
{
	return strcmp(name, "ecnt_shim_delay1ms") == 0 ||
	       strcmp(name, "ecnt_shim_delayDmtSymbols") == 0 ||
	       strcmp(name, "ecnt_shim_linux_pause") == 0;
}

static bool should_null_section(const char *sname)
{
	size_t i;

	if (strcmp(sname, "__versions") == 0 ||
	    strcmp(sname, ".pdr") == 0 ||
	    strcmp(sname, ".rel.pdr") == 0 ||
	    strcmp(sname, ".text.delay1ms") == 0 ||
	    strcmp(sname, ".rel.text.delay1ms") == 0 ||
	    strcmp(sname, ".text.delayDmtSymbols") == 0 ||
	    strcmp(sname, ".rel.text.delayDmtSymbols") == 0 ||
	    strcmp(sname, ".text.linux_pause") == 0 ||
	    strcmp(sname, ".rel.text.linux_pause") == 0)
		return true;

	if (strncmp(sname, ".rel.text.", 10) == 0) {
		const char *fn = sname + 10;
		for (i = 0; i < NUM_RTS_STUBS; i++) {
			if (strcmp(fn, g_rts_stubs[i]) == 0)
				return true;
		}
	}
	return false;
}

struct elf_view {
	uint8_t *buf;
	size_t len;
	uint32_t shoff;
	uint16_t shentsize;
	uint16_t shnum;
	uint16_t shstrndx;
	uint32_t shstr_off;
	uint32_t shstr_sz;
};

static int parse_elf(uint8_t *buf, size_t len, struct elf_view *ev)
{
	if (len < 52)
		return -1;
	if (memcmp(buf, "\x7f""ELF\x01\x02", 6) != 0)
		return -1;
	if (rd16be(buf + 16) != 1 || rd16be(buf + 18) != 8) /* ET_REL, EM_MIPS */
		return -1;

	ev->buf = buf;
	ev->len = len;
	ev->shoff = rd32be(buf + 32);
	ev->shentsize = rd16be(buf + 46);
	ev->shnum = rd16be(buf + 48);
	ev->shstrndx = rd16be(buf + 50);

	if (ev->shentsize != 40 || ev->shnum == 0 || ev->shstrndx >= ev->shnum)
		return -1;
	if ((uint64_t)ev->shoff + (uint64_t)ev->shnum * 40 > len)
		return -1;

	ev->shstr_off = rd32be(buf + ev->shoff + (size_t)ev->shstrndx * 40 + 16);
	ev->shstr_sz = rd32be(buf + ev->shoff + (size_t)ev->shstrndx * 40 + 20);
	if ((uint64_t)ev->shstr_off + ev->shstr_sz > len)
		return -1;
	return 0;
}

static uint8_t *shdr_ptr(const struct elf_view *ev, uint16_t idx)
{
	return ev->buf + ev->shoff + (size_t)idx * 40;
}

static const char *sec_name(const struct elf_view *ev, uint16_t idx)
{
	uint32_t noff = rd32be(shdr_ptr(ev, idx));
	if (noff >= ev->shstr_sz)
		return "";
	return (const char *)(ev->buf + ev->shstr_off + noff);
}

static int find_section(const struct elf_view *ev, const char *name)
{
	uint16_t i;

	for (i = 1; i < ev->shnum; i++) {
		if (rd32be(shdr_ptr(ev, i) + 4) == SHT_NULL)
			continue;
		if (strcmp(sec_name(ev, i), name) == 0)
			return (int)i;
	}
	return -1;
}

static int parse_tmpl(const struct elf_view *tv,
		      const uint8_t **modinfo, size_t *modinfo_sz,
		      const uint8_t **thismod, size_t *thismod_sz,
		      uint32_t *thismod_align,
		      uint32_t *init_off, uint32_t *exit_off)
{
	int s_modinfo, s_thismod, s_rel_thismod;
	uint32_t sym_idx, str_idx, sym_off, sym_sz, str_off, str_sz;
	uint32_t roff, rsz, k;
	bool got_init = false, got_exit = false;

	s_modinfo = find_section(tv, ".modinfo");
	s_thismod = find_section(tv, ".gnu.linkonce.this_module");
	s_rel_thismod = find_section(tv, ".rel.gnu.linkonce.this_module");
	if (s_modinfo < 0 || s_thismod < 0 || s_rel_thismod < 0) {
		fprintf(stderr, "error: tmpl.ko missing required module sections\n");
		return -1;
	}

	*modinfo = tv->buf + rd32be(shdr_ptr(tv, (uint16_t)s_modinfo) + 16);
	*modinfo_sz = rd32be(shdr_ptr(tv, (uint16_t)s_modinfo) + 20);
	*thismod = tv->buf + rd32be(shdr_ptr(tv, (uint16_t)s_thismod) + 16);
	*thismod_sz = rd32be(shdr_ptr(tv, (uint16_t)s_thismod) + 20);
	*thismod_align = rd32be(shdr_ptr(tv, (uint16_t)s_thismod) + 32);

	roff = rd32be(shdr_ptr(tv, (uint16_t)s_rel_thismod) + 16);
	rsz = rd32be(shdr_ptr(tv, (uint16_t)s_rel_thismod) + 20);
	sym_idx = rd32be(shdr_ptr(tv, (uint16_t)s_rel_thismod) + 24);
	if (sym_idx >= tv->shnum)
		return -1;
	sym_off = rd32be(shdr_ptr(tv, (uint16_t)sym_idx) + 16);
	sym_sz = rd32be(shdr_ptr(tv, (uint16_t)sym_idx) + 20);
	str_idx = rd32be(shdr_ptr(tv, (uint16_t)sym_idx) + 24);
	if (str_idx >= tv->shnum)
		return -1;
	str_off = rd32be(shdr_ptr(tv, (uint16_t)str_idx) + 16);
	str_sz = rd32be(shdr_ptr(tv, (uint16_t)str_idx) + 20);

	for (k = 0; k + 8 <= rsz; k += 8) {
		uint32_t r_offset = rd32be(tv->buf + roff + k);
		uint32_t r_info = rd32be(tv->buf + roff + k + 4);
		uint32_t r_sym = r_info >> 8;
		uint32_t st_name;
		const char *sname;

		if ((uint64_t)r_sym * 16 + 16 > sym_sz)
			continue;
		st_name = rd32be(tv->buf + sym_off + r_sym * 16);
		if (st_name >= str_sz)
			continue;
		sname = (const char *)(tv->buf + str_off + st_name);
		if (strcmp(sname, "init_module") == 0) {
			*init_off = r_offset;
			got_init = true;
		} else if (strcmp(sname, "cleanup_module") == 0) {
			*exit_off = r_offset;
			got_exit = true;
		}
	}

	if (!got_init || !got_exit) {
		fprintf(stderr, "error: tmpl.ko init_module/cleanup_module relocs not found\n");
		return -1;
	}
	return 0;
}

struct dynbuf {
	uint8_t *data;
	size_t len;
	size_t cap;
};

static int dynbuf_append(struct dynbuf *db, const void *src, size_t n)
{
	if (db->len + n > db->cap) {
		size_t ncap = db->cap ? db->cap * 2 : 65536;
		uint8_t *nd;
		while (ncap < db->len + n)
			ncap *= 2;
		nd = realloc(db->data, ncap);
		if (!nd)
			return -1;
		db->data = nd;
		db->cap = ncap;
	}
	memcpy(db->data + db->len, src, n);
	db->len += n;
	return 0;
}

static int dynbuf_align(struct dynbuf *db, size_t align)
{
	static const uint8_t zeros[64] = { 0 };
	size_t rem;

	if (align <= 1)
		return 0;
	rem = db->len % align;
	if (rem == 0)
		return 0;
	return dynbuf_append(db, zeros, align - rem);
}

static int cmd_repatch(const char *raw_path, const char *tmpl_path,
		       const char *out_path)
{
	size_t raw_len = 0, tmpl_len = 0;
	uint8_t *raw_buf = NULL, *tmpl_buf = NULL;
	struct elf_view rv, tv;
	const uint8_t *tmpl_modinfo = NULL, *tmpl_thismod = NULL;
	size_t tmpl_modinfo_sz = 0, tmpl_thismod_sz = 0;
	uint32_t tmpl_thismod_align = 16, tmpl_init_off = 0, tmpl_exit_off = 0;
	static const uint8_t pf_old[2][12] = {
		{ 0x8c,0x62,0x00,0x0c, 0x34,0x42,0x80,0x00, 0xac,0x62,0x00,0x0c },
		{ 0x8c,0x43,0x00,0x0c, 0x34,0x63,0x80,0x00, 0xac,0x43,0x00,0x0c },
	};
	static const uint8_t pf_new[2][12] = {
		{ 0x8c,0x62,0x00,0x10, 0x34,0x42,0x80,0x00, 0xac,0x62,0x00,0x10 },
		{ 0x8c,0x43,0x00,0x10, 0x34,0x63,0x80,0x00, 0xac,0x43,0x00,0x10 },
	};
	static const uint8_t stub_insn[8] = {
		0x03, 0xe0, 0x00, 0x08, 0x00, 0x00, 0x10, 0x21 /* jr ra; move v0, zero */
	};
	int pf_count = 0, p, s_sym = -1, s_str = -1;
	int s_modinfo = -1, s_thismod = -1, s_rel_thismod = -1;
	uint32_t sym_off, sym_sz, nsyms, str_off, str_sz, i;
	uint32_t rts_mask = 0;
	int undef_found = 0;
	uint32_t old_init_idx = UINT32_MAX, old_exit_idx = UINT32_MAX;
	struct dynbuf new_strtab = { 0 };
	struct dynbuf out = { 0 };
	uint8_t *new_symtab = NULL;
	uint32_t *remap = NULL;
	uint32_t new_sh_info = 0, out_idx = 0;
	uint32_t off_strtab, off_modinfo, off_thismod, off_rel_thismod;
	uint8_t rel_thismod[16];
	char tmp_path[512];
	int out_fd = -1;
	int ret = 1;

	raw_buf = read_file_all(raw_path, &raw_len);
	tmpl_buf = read_file_all(tmpl_path, &tmpl_len);
	if (!raw_buf || !tmpl_buf)
		goto out;

	if (parse_elf(raw_buf, raw_len, &rv) < 0) {
		fprintf(stderr, "error: %s is not a valid ELF32-MSB MIPS relocatable\n", raw_path);
		goto out;
	}
	if (parse_elf(tmpl_buf, tmpl_len, &tv) < 0) {
		fprintf(stderr, "error: %s is not a valid ELF32-MSB MIPS template\n", tmpl_path);
		goto out;
	}
	if (parse_tmpl(&tv, &tmpl_modinfo, &tmpl_modinfo_sz,
		       &tmpl_thismod, &tmpl_thismod_sz, &tmpl_thismod_align,
		       &tmpl_init_off, &tmpl_exit_off) < 0)
		goto out;

	/* 1. Patch PF_NOFREEZE task_struct->flags offset (0x0c -> 0x10) */
	for (p = 0; p < 2; p++) {
		size_t pos;
		for (pos = 0; pos + 12 <= raw_len; pos += 4) {
			if (memcmp(raw_buf + pos, pf_old[p], 12) == 0) {
				memcpy(raw_buf + pos, pf_new[p], 12);
				pf_count++;
			}
		}
	}
	if (pf_count != 1) {
		fprintf(stderr, "error: expected 1 PF_NOFREEZE site, found %d\n", pf_count);
		goto out;
	}

	/* 2. Locate key sections in raw_ko */
	for (i = 1; i < rv.shnum; i++) {
		uint32_t stype = rd32be(shdr_ptr(&rv, (uint16_t)i) + 4);
		if (stype == SHT_SYMTAB) {
			s_sym = (int)i;
			s_str = (int)rd32be(shdr_ptr(&rv, (uint16_t)i) + 24);
		}
	}
	s_modinfo = find_section(&rv, ".modinfo");
	s_thismod = find_section(&rv, ".gnu.linkonce.this_module");
	s_rel_thismod = find_section(&rv, ".rel.gnu.linkonce.this_module");
	if (s_sym < 0 || s_str < 0 || s_str >= rv.shnum ||
	    s_modinfo < 0 || s_thismod < 0 || s_rel_thismod < 0) {
		fprintf(stderr, "error: raw module missing required sections\n");
		goto out;
	}

	sym_off = rd32be(shdr_ptr(&rv, (uint16_t)s_sym) + 16);
	sym_sz = rd32be(shdr_ptr(&rv, (uint16_t)s_sym) + 20);
	nsyms = sym_sz / 16;
	str_off = rd32be(shdr_ptr(&rv, (uint16_t)s_str) + 16);
	str_sz = rd32be(shdr_ptr(&rv, (uint16_t)s_str) + 20);
	if ((uint64_t)sym_off + sym_sz > raw_len || (uint64_t)str_off + str_sz > raw_len)
		goto out;

	/* 3. Stub all 20 RTS log functions + rebuild .strtab + mark UND/GLOBAL */
	if (dynbuf_append(&new_strtab, "", 1) < 0)
		goto out;

	for (i = 0; i < nsyms; i++) {
		uint8_t *sym = raw_buf + sym_off + (size_t)i * 16;
		uint32_t st_name = rd32be(sym);
		uint32_t st_value = rd32be(sym + 4);
		uint8_t st_info = sym[12];
		uint16_t st_shndx = rd16be(sym + 14);
		const char *orig_name = (st_name < str_sz) ?
					(const char *)(raw_buf + str_off + st_name) : "";
		const char *new_name;
		int rts_i;

		/* RTS log stub check (before rename, original symbol name) */
		rts_i = find_rts_stub_idx(orig_name);
		if (rts_i >= 0 && st_shndx > 0 && st_shndx < rv.shnum) {
			uint8_t *tsh = shdr_ptr(&rv, st_shndx);
			uint32_t t_off = rd32be(tsh + 16);
			uint32_t t_sz = rd32be(tsh + 20);
			const char *tname = sec_name(&rv, st_shndx);

			if ((uint64_t)st_value + 8 > t_sz || (uint64_t)t_off + st_value + 8 > raw_len) {
				fprintf(stderr, "error: RTS stub %s out of range\n", orig_name);
				goto out;
			}
			/* If monolithic .text (3.18.21), zero relocs inside [st_value, st_value+8) */
			if (strcmp(tname, ".text") == 0) {
				uint16_t rs;
				for (rs = 1; rs < rv.shnum; rs++) {
					uint8_t *rsh = shdr_ptr(&rv, rs);
					if (rd32be(rsh + 4) == SHT_REL &&
					    rd32be(rsh + 28) == st_shndx) {
						uint32_t ro = rd32be(rsh + 16);
						uint32_t rsz = rd32be(rsh + 20);
						uint32_t rk;
						for (rk = 0; rk + 8 <= rsz; rk += 8) {
							uint32_t rel_off = rd32be(raw_buf + ro + rk);
							if (rel_off >= st_value && rel_off < st_value + 8) {
								wr32be(raw_buf + ro + rk, 0);
								wr32be(raw_buf + ro + rk + 4, 0);
							}
						}
					}
				}
			}
			memcpy(raw_buf + t_off + st_value, stub_insn, 8);
			rts_mask |= (1U << rts_i);
		}

		new_name = lookup_rename(orig_name);
		if (st_name != 0) {
			uint32_t new_noff = (uint32_t)new_strtab.len;
			if (dynbuf_append(&new_strtab, new_name, strlen(new_name) + 1) < 0)
				goto out;
			wr32be(sym, new_noff);
		}

		if (is_undef_override(new_name)) {
			wr32be(sym + 4, 0);    /* st_value = 0 */
			wr32be(sym + 8, 0);    /* st_size = 0 */
			sym[12] = 0x10;        /* STB_GLOBAL | STT_NOTYPE */
			sym[13] = 0;
			wr16be(sym + 14, 0);   /* SHN_UNDEF */
			undef_found++;
		} else if (strcmp(new_name, "init_module") == 0) {
			sym[12] = (uint8_t)((STB_GLOBAL << 4) | (st_info & 0x0f));
			old_init_idx = i;
		} else if (strcmp(new_name, "cleanup_module") == 0) {
			sym[12] = (uint8_t)((STB_GLOBAL << 4) | (st_info & 0x0f));
			old_exit_idx = i;
		} else if (strcmp(new_name, "__this_module") == 0) {
			wr32be(sym + 8, (uint32_t)tmpl_thismod_sz);
		}
	}

	if (rts_mask != ((1U << NUM_RTS_STUBS) - 1U)) {
		fprintf(stderr, "error: missing RTS stub symbols (mask=0x%x)\n", rts_mask);
		goto out;
	}
	if (undef_found != 3) {
		fprintf(stderr, "error: expected 3 delay/pause UND targets, found %d\n", undef_found);
		goto out;
	}
	if (old_init_idx == UINT32_MAX || old_exit_idx == UINT32_MAX) {
		fprintf(stderr, "error: init_module or cleanup_module symbol not found\n");
		goto out;
	}

	/* 4. Partition .symtab (STB_LOCAL first, then STB_GLOBAL/STB_WEAK) */
	new_symtab = malloc(sym_sz);
	remap = malloc((size_t)nsyms * sizeof(uint32_t));
	if (!new_symtab || !remap)
		goto out;

	out_idx = 0;
	for (i = 0; i < nsyms; i++) {
		const uint8_t *sym = raw_buf + sym_off + (size_t)i * 16;
		if ((sym[12] >> 4) == STB_LOCAL) {
			memcpy(new_symtab + (size_t)out_idx * 16, sym, 16);
			remap[i] = out_idx++;
		}
	}
	new_sh_info = out_idx;
	for (i = 0; i < nsyms; i++) {
		const uint8_t *sym = raw_buf + sym_off + (size_t)i * 16;
		if ((sym[12] >> 4) != STB_LOCAL) {
			memcpy(new_symtab + (size_t)out_idx * 16, sym, 16);
			remap[i] = out_idx++;
		}
	}
	memcpy(raw_buf + sym_off, new_symtab, sym_sz);
	wr32be(shdr_ptr(&rv, (uint16_t)s_sym) + 28, new_sh_info);

	/* 5. Null unwanted sections & remap r_sym in all remaining SHT_REL sections */
	for (i = 1; i < rv.shnum; i++) {
		uint8_t *sh = shdr_ptr(&rv, (uint16_t)i);
		const char *sname = sec_name(&rv, (uint16_t)i);

		if (should_null_section(sname)) {
			memset(sh + 4, 0, 36); /* keep sh_name, set sh_type=SHT_NULL & rest 0 */
			continue;
		}
		if ((int)i == s_rel_thismod)
			continue;
		if (rd32be(sh + 4) == SHT_REL && (int)rd32be(sh + 24) == s_sym) {
			uint32_t ro = rd32be(sh + 16);
			uint32_t rsz = rd32be(sh + 20);
			uint32_t rk;
			for (rk = 0; rk + 8 <= rsz; rk += 8) {
				uint32_t r_info = rd32be(raw_buf + ro + rk + 4);
				uint32_t r_sym = r_info >> 8;
				uint32_t r_type = r_info & 0xffU;
				if (r_info == 0)
					continue;
				if (r_sym >= nsyms) {
					fprintf(stderr, "error: invalid r_sym %u in %s\n", r_sym, sname);
					goto out;
				}
				wr32be(raw_buf + ro + rk + 4, (remap[r_sym] << 8) | r_type);
			}
		}
	}

	/* 6. Build output: original buffer + appended strtab/modinfo/this_module/rel */
	if (dynbuf_append(&out, raw_buf, raw_len) < 0)
		goto out;

	if (dynbuf_align(&out, 4) < 0)
		goto out;
	off_strtab = (uint32_t)out.len;
	if (dynbuf_append(&out, new_strtab.data, new_strtab.len) < 0)
		goto out;

	if (dynbuf_align(&out, 4) < 0)
		goto out;
	off_modinfo = (uint32_t)out.len;
	if (dynbuf_append(&out, tmpl_modinfo, tmpl_modinfo_sz) < 0)
		goto out;

	if (dynbuf_align(&out, tmpl_thismod_align ? tmpl_thismod_align : 16) < 0)
		goto out;
	off_thismod = (uint32_t)out.len;
	if (dynbuf_append(&out, tmpl_thismod, tmpl_thismod_sz) < 0)
		goto out;

	if (dynbuf_align(&out, 4) < 0)
		goto out;
	off_rel_thismod = (uint32_t)out.len;
	wr32be(rel_thismod + 0, tmpl_init_off);
	wr32be(rel_thismod + 4, (remap[old_init_idx] << 8) | R_MIPS_32);
	wr32be(rel_thismod + 8, tmpl_exit_off);
	wr32be(rel_thismod + 12, (remap[old_exit_idx] << 8) | R_MIPS_32);
	if (dynbuf_append(&out, rel_thismod, sizeof(rel_thismod)) < 0)
		goto out;

	/* Patch section headers inside output buffer at rv.shoff */
	{
		uint8_t *sh_str = out.data + rv.shoff + (size_t)s_str * 40;
		uint8_t *sh_mod = out.data + rv.shoff + (size_t)s_modinfo * 40;
		uint8_t *sh_tm  = out.data + rv.shoff + (size_t)s_thismod * 40;
		uint8_t *sh_rtm = out.data + rv.shoff + (size_t)s_rel_thismod * 40;

		wr32be(sh_str + 16, off_strtab);
		wr32be(sh_str + 20, (uint32_t)new_strtab.len);

		wr32be(sh_mod + 16, off_modinfo);
		wr32be(sh_mod + 20, (uint32_t)tmpl_modinfo_sz);
		wr32be(sh_mod + 32, 1);

		wr32be(sh_tm + 16, off_thismod);
		wr32be(sh_tm + 20, (uint32_t)tmpl_thismod_sz);
		wr32be(sh_tm + 32, tmpl_thismod_align);

		wr32be(sh_rtm + 16, off_rel_thismod);
		wr32be(sh_rtm + 20, sizeof(rel_thismod));
		wr32be(sh_rtm + 24, (uint32_t)s_sym);
		wr32be(sh_rtm + 28, (uint32_t)s_thismod);
	}

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", out_path);
	out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out_fd < 0) {
		fprintf(stderr, "error: open(%s): %s\n", tmp_path, strerror(errno));
		goto out;
	}
	if (write_all(out_fd, out.data, out.len) < 0 || fsync(out_fd) < 0) {
		fprintf(stderr, "error: write(%s): %s\n", tmp_path, strerror(errno));
		goto out;
	}
	close(out_fd);
	out_fd = -1;
	if (rename(tmp_path, out_path) < 0) {
		fprintf(stderr, "error: rename(%s -> %s): %s\n",
			tmp_path, out_path, strerror(errno));
		unlink(tmp_path);
		goto out;
	}

	fprintf(stderr,
		"repatched OK -> %s (%zu bytes, this_module=%zuB, init@0x%x, exit@0x%x)\n",
		out_path, out.len, tmpl_thismod_sz, tmpl_init_off, tmpl_exit_off);
	ret = 0;

out:
	if (out_fd >= 0) {
		close(out_fd);
		unlink(tmp_path);
	}
	free(raw_buf);
	free(tmpl_buf);
	free(new_strtab.data);
	free(out.data);
	free(new_symtab);
	free(remap);
	return ret;
}

static int cmd_check_vermagic(const char *ko_path, const char *uname_r)
{
	size_t len = 0;
	uint8_t *buf = read_file_all(ko_path, &len);
	struct elf_view ev;
	int s_mod;
	uint32_t off, sz;
	char needle[128];
	const uint8_t *p, *end;
	size_t nlen;
	int ret = 1;

	if (!buf)
		return 1;
	if (parse_elf(buf, len, &ev) < 0)
		goto out;
	s_mod = find_section(&ev, ".modinfo");
	if (s_mod < 0)
		goto out;
	off = rd32be(shdr_ptr(&ev, (uint16_t)s_mod) + 16);
	sz = rd32be(shdr_ptr(&ev, (uint16_t)s_mod) + 20);
	if ((uint64_t)off + sz > len)
		goto out;

	snprintf(needle, sizeof(needle), "vermagic=%s ", uname_r);
	nlen = strlen(needle);
	p = buf + off;
	end = p + sz;
	while (p < end) {
		if ((size_t)(end - p) >= nlen && memcmp(p, needle, nlen) == 0) {
			ret = 0;
			break;
		}
		p += strnlen((const char *)p, (size_t)(end - p)) + 1;
	}

out:
	free(buf);
	return ret;
}

int main(int argc, char **argv)
{
	if (argc == 4 && strcmp(argv[1], "extract") == 0)
		return cmd_extract(argv[2], argv[3]);
	if (argc == 5 && strcmp(argv[1], "repatch") == 0)
		return cmd_repatch(argv[2], argv[3], argv[4]);
	if (argc == 4 && strcmp(argv[1], "check-vermagic") == 0)
		return cmd_check_vermagic(argv[2], argv[3]);

	fprintf(stderr,
		"Usage:\n"
		"  %s extract <mtd_or_file> <out_raw_ko>\n"
		"  %s repatch <raw_ko> <tmpl_ko> <out_618_ko>\n"
		"  %s check-vermagic <ko> <uname_r>\n",
		argv[0], argv[0], argv[0]);
	return 2;
}
