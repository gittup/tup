/* vim: set ts=8 sw=8 sts=8 noet tw=78:
 *
 * tup - A file-based build system
 *
 * Copyright (C) 2008-2026  Mike Shal <marfey@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#define _ATFILE_SOURCE
#include "file.h"
#include "mempool.h"
#include "debug.h"
#include "db.h"
#include "fileio.h"
#include "config.h"
#include "entry.h"
#include "option.h"
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>

static struct file_entry *new_entry(const char *filename);
static void check_unlink_list(const char *filename, struct file_entry_head *u_head);
static void handle_unlink(struct file_info *info);
static int update_write_info(FILE *f, tupid_t cmdid, struct file_info *info,
			     int *warnings, enum check_type_t check_only);
static int update_read_info(FILE *f, tupid_t cmdid, struct file_info *info,
			    int full_deps, tupid_t vardt,
			    int *important_link_removed);
static int add_config_files_locked(struct file_info *finfo, struct tup_entry *tent, int full_deps);
static int add_parser_files_locked(struct file_info *finfo,
				   struct tent_entries *root, tupid_t vardt,
				   int full_deps);

static struct mempool pool = MEMPOOL_INITIALIZER(struct file_entry);

int init_file_info(struct file_info *info, int do_unlink)
{
	TAILQ_INIT(&info->read_list);
	TAILQ_INIT(&info->write_list);
	TAILQ_INIT(&info->unlink_list);
	TAILQ_INIT(&info->var_list);
	LIST_INIT(&info->directory_reads);
	TAILQ_INIT(&info->mapping_list);
	TAILQ_INIT(&info->tmpdir_list);
	tent_tree_init(&info->sticky_root);
	tent_tree_init(&info->normal_root);
	tent_tree_init(&info->group_sticky_root);
	tent_tree_init(&info->used_groups_root);
	tent_tree_init(&info->output_root);
	tent_tree_init(&info->exclusion_root);
	pthread_mutex_init(&info->lock, NULL);
	pthread_cond_init(&info->cond, NULL);
	info->server_fail = 0;
	info->open_count = 0;
	info->do_unlink = do_unlink;
	return 0;
}

void cleanup_file_info(struct file_info *info)
{
	struct directory_read *read;

	while((read = LIST_FIRST(&info->directory_reads)) != NULL) {
		LIST_REMOVE(read, list);
		free(read);
	}
	free_tent_tree(&info->exclusion_root);
	free_tent_tree(&info->output_root);
	free_tent_tree(&info->used_groups_root);
	free_tent_tree(&info->group_sticky_root);
	free_tent_tree(&info->normal_root);
	free_tent_tree(&info->sticky_root);
}

int record_directory_read(struct file_info *info, const char *path,
			  const unsigned char signature[TUP_DIR_SIGNATURE_SIZE])
{
	struct directory_read *read;
	size_t len = strlen(path) + 1;

	/* Keep the first view if a listing changes during the command. That
	 * way the next update can pick up changes that happened during the run.
	 */
	LIST_FOREACH(read, &info->directory_reads, list) {
		if(strcmp(read->path, path) == 0)
			return 0;
	}
	read = malloc(sizeof(*read) + len);
	if(!read) {
		perror("malloc");
		return -1;
	}
	memcpy(read->path, path, len);
	memcpy(read->signature, signature, sizeof(read->signature));
	LIST_INSERT_HEAD(&info->directory_reads, read, list);
	return 0;
}

void finfo_lock(struct file_info *info)
{
	pthread_mutex_lock(&info->lock);
}

void finfo_unlock(struct file_info *info)
{
	pthread_mutex_unlock(&info->lock);
}

#ifndef _WIN32
static int get_symlink(const char *filename, char **ret)
{
	char linkbuf[PATH_MAX];
	ssize_t linklen;
	linklen = readlinkat(tup_top_fd(), filename, linkbuf, sizeof(linkbuf));
	if(linklen <= 0)
		return 0;
	linkbuf[linklen] = 0;
	if(linkbuf[0] == '/') {
		*ret = strdup(linkbuf);
		if(!*ret) {
			perror("strdup");
			return -1;
		}
	} else {
		const char *last_slash;
		int dirlen;
		last_slash = strrchr(filename, '/');
		if(!last_slash) {
			*ret = malloc(linklen + 1);
			strcpy(*ret, linkbuf);
		} else {
			dirlen = last_slash - filename + 1;
			*ret = malloc(dirlen + linklen + 1);
			if(!*ret) {
				perror("malloc");
				return -1;
			}
			strncpy(*ret, filename, dirlen);
			strcpy(*ret + dirlen, linkbuf);
		}
	}
	return 0;
}

static int add_symlinks(const char *path, struct file_info *finfo)
{
	char *linkpath = NULL;

	if(get_symlink(path, &linkpath) < 0)
		return -1;
	if(linkpath) {
		if(handle_open_file(ACCESS_READ, linkpath, finfo) < 0) {
			fprintf(stderr, "tup error: Failed to call handle_open_file on a symlink event '%s'\n", linkpath);
			free(linkpath);
			return -1;
		}
		free(linkpath);
	}
	return 0;
}
#endif

int handle_file_dtent(enum access_type at, struct tup_entry *dtent,
		      const char *filename, struct file_info *info)
{
	if(is_full_path(filename)) {
		return handle_file(at, filename, "", info);
	} else {
		if(dtent->tnode.tupid == DOT_DT) {
			return handle_file(at, filename, "", info);
		} else {
			char fullname[PATH_MAX];
			int rc;

			fullname[0] = '.';
			rc = snprint_tup_entry(fullname+1, sizeof(fullname)-1, dtent);
			if(rc >= PATH_MAX) {
				fprintf(stderr, "tup error: string size too small in handle_file_dtent\n");
				return -1;
			}
			if(snprintf(fullname+rc+1, sizeof(fullname)-rc-1, "/%s", filename) >= PATH_MAX) {
				fprintf(stderr, "tup error: string size too small in handle_file_dtent\n");
				return -1;
			}
			return handle_file(at, fullname, "", info);
		}
	}
}

int handle_file(enum access_type at, const char *filename, const char *file2,
		struct file_info *info)
{
	DEBUGP("received file '%s' in mode %i\n", filename, at);
	int rc;

	finfo_lock(info);
	if(at == ACCESS_RENAME) {
		rc = handle_rename(filename, file2, info);
	} else {
		rc = handle_open_file(at, filename, info);
#ifndef _WIN32
		if(at == ACCESS_READ) {
			if(add_symlinks(filename, info) < 0)
				return -1;
		}
#endif
	}
	finfo_unlock(info);

	return rc;
}

int handle_open_file(enum access_type at, const char *filename,
		     struct file_info *info)
{
	struct file_entry *fent;
	int rc = 0;

	fent = new_entry(filename);
	if(!fent) {
		return -1;
	}

	switch(at) {
		case ACCESS_READ:
			TAILQ_INSERT_TAIL(&info->read_list, fent, list);
			break;
		case ACCESS_WRITE:
			check_unlink_list(filename, &info->unlink_list);
			TAILQ_INSERT_TAIL(&info->write_list, fent, list);
			break;
		case ACCESS_UNLINK:
			TAILQ_INSERT_TAIL(&info->unlink_list, fent, list);
			break;
		case ACCESS_VAR:
			TAILQ_INSERT_TAIL(&info->var_list, fent, list);
			break;
		case ACCESS_RENAME:
		default:
			fprintf(stderr, "Invalid event type: %i\n", at);
			rc = -1;
			break;
	}

	return rc;
}

static int save_directory_reads(tupid_t cmdid, struct file_info *info)
{
#ifndef _WIN32
	struct directory_read *read;
	/* The runtime signature hashes the backing directory, not the job's
	 * private mappings. Add back only this command's published outputs;
	 * a fresh listing could inadvertently include new inputs it never saw.
	 */
	LIST_FOREACH(read, &info->directory_reads, list) {
		struct tent_tree *output;
		RB_FOREACH(output, tent_entries, &info->output_root) {
			struct tup_entry *tent = output->tent;
			char dir[PATH_MAX];
			char absolute_dir[PATH_MAX];
			char relative[PATH_MAX];
			struct stat st;

			if(snprint_tup_entry(dir, sizeof(dir), tent->parent) >= (int)sizeof(dir))
				return -1;
			if(strcmp(*dir ? dir + 1 : ".", read->path) != 0)
				continue;
			if(snprintf(relative, sizeof(relative), ".%s/%s", dir, tent->name.s) >= (int)sizeof(relative) ||
			   snprintf(absolute_dir, sizeof(absolute_dir), "%s%s", get_tup_top(), dir) >= (int)sizeof(absolute_dir))
				return -1;
			if(fstatat(tup_top_fd(), relative, &st, AT_SYMLINK_NOFOLLOW) < 0) {
				if(errno == ENOENT)
					continue;
				perror(relative);
				return -1;
			}
			if(tup_dir_signature_add_path(read->signature, absolute_dir, tent->name.s,
						      (st.st_mode & S_IFMT) >> 12, &info->exclusion_root) < 0)
				return -1;
		}
	}
#endif
	return tup_db_save_directory_reads(cmdid, &info->directory_reads);
}

int write_files(FILE *f, tupid_t cmdid, struct file_info *info, int *warnings,
		enum check_type_t check_only,
		int full_deps, tupid_t vardt,
		int *important_link_removed)
{
	struct tmpdir *tmpdir;
	int tmpdir_bork = 0;
	int rc1 = 0, rc2 = 0;

	finfo_lock(info);
	handle_unlink(info);

	if(check_only == CHECK_SUCCESS) {
		while(!TAILQ_EMPTY(&info->tmpdir_list)) {
			struct tup_entry *match = NULL;

			tmpdir = TAILQ_FIRST(&info->tmpdir_list);
			if(exclusion_match(f, &info->exclusion_root, tmpdir->dirname, &match) < 0)
				return -1;
			if(match) {
				if(mkdir(tmpdir->dirname, 0777) < 0) {
					if(errno != EEXIST) {
						perror(tmpdir->dirname);
						fprintf(f, "tup error: Unable to create directory '%s'\n", tmpdir->dirname);
						return -1;
					}
				}
			} else {
				fprintf(f, "tup error: Directory '%s' was created, but not subsequently removed. Only temporary directories can be created by commands.\n", tmpdir->dirname);
				tmpdir_bork = 1;
			}
			TAILQ_REMOVE(&info->tmpdir_list, tmpdir, list);
			free(tmpdir->dirname);
			free(tmpdir);
		}
		if(tmpdir_bork) {
			finfo_unlock(info);
			return -1;
		}
	}

	rc1 = update_write_info(f, cmdid, info, warnings, check_only);

	/* Only process file inputs if the command wasn't signaled. We
	 * obviously need to check them if the command succeeded to ensure DAG
	 * consistency, and they can also help to check when the command
	 * returns a failure code (ie: if a header file was missing because it
	 * hasn't been generated yet since we didn't declare it as an input).
	 * When the command fails due to a signal, however, there's no value
	 * in checking file inputs since presumably the user just wants to get
	 * back to the commandline ASAP.
	 */
	if(check_only != CHECK_SIGNALLED) {
		rc2 = update_read_info(f, cmdid, info, full_deps, vardt, important_link_removed);
	}
	if(rc1 == 0 && rc2 == 0 && check_only == CHECK_SUCCESS)
		rc2 = save_directory_reads(cmdid, info);
	finfo_unlock(info);

	if(rc1 == 0 && rc2 == 0)
		return 0;
	if(rc2 < 0) {
		if(check_only == CHECK_SUCCESS) {
			if(rc1 < 0) {
				fprintf(f, " *** Command ran successfully, but failed due to errors processing both the input and output dependencies.\n");
			} else {
				fprintf(f, " *** Command ran successfully, but failed due to errors processing input dependencies.\n");
			}
		} else {
			fprintf(f, " *** Additionally, the command failed to process input dependencies. These should probably be fixed before addressing the command failure.\n");
		}
	} else {
		if(rc1 < 0) {
			/* Only print file write error if the rest succeeded.
			 * We generally expect not to write the output files if
			 * the command fails.
			 */
			if(check_only == CHECK_SUCCESS) {
				fprintf(f, " *** Command failed due to errors processing the output dependencies.\n");
			}
		}
	}
	return -1;
}

int add_config_files(struct file_info *finfo, struct tup_entry *tent, int full_deps)
{
	int rc;
	finfo_lock(finfo);
	rc = add_config_files_locked(finfo, tent, full_deps);
	finfo_unlock(finfo);
	return rc;
}

int add_parser_files(struct file_info *finfo, struct tent_entries *root,
		     tupid_t vardt, int full_deps)
{
	int rc;
	finfo_lock(finfo);
	rc = add_parser_files_locked(finfo, root, vardt, full_deps);
	finfo_unlock(finfo);
	return rc;
}

static int add_node_to_tree(tupid_t dt, const char *filename,
			    struct tent_entries *root, int full_deps)
{
	tupid_t new_dt;
	struct path_element *pel = NULL;
	struct pel_group pg;
	struct tup_entry *tent;
	struct tup_entry *new_dtent;

	if(get_path_elements(filename, &pg) < 0)
		return -1;

	new_dt = find_dir_tupid_dt_pg(dt, &pg, &pel, SOTGV_CREATE_GHOSTS, full_deps);
	if(new_dt < 0)
		return -1;
	if(new_dt == 0) {
		del_pel_group(&pg);
		return 0;
	}
	if(pel == NULL) {
		/* This can happen for the '.' entry */
		del_pel_group(&pg);
		return 0;
	}

	if(tup_entry_add(new_dt, &new_dtent) < 0)
		return -1;
	if(tup_db_select_tent_part(new_dtent, pel->path, pel->len, &tent) < 0)
		return -1;
	if(!tent) {
		struct timespec mtime = INVALID_MTIME;
		int type = TUP_NODE_GHOST;
		if(full_deps && (pg.pg_flags & PG_OUTSIDE_TUP)) {
			if(get_outside_tup_mtime(new_dtent, pel, &mtime) < 0)
				return -1;
		}
		/* Note that full-path entries are always ghosts since we don't
		 * scan them. Files can still have a valid mtime, and
		 * directories have an mtime of 0, though.
		 */
		if(tup_db_node_insert_tent(new_dtent, pel->path, pel->len, type, mtime, -1, &tent) < 0) {
			fprintf(stderr, "tup error: Node '%.*s' doesn't exist in directory %lli, and no luck creating a ghost node there.\n", pel->len, pel->path, new_dt);
			return -1;
		}
	}
	free_pel(pel);
	del_pel_group(&pg);

	if(tent->type == TUP_NODE_DIR || tent->type == TUP_NODE_GENERATED_DIR || tent->mtime.tv_sec == 0) {
		/* We don't track dependencies on directory nodes for commands. Note that
		 * some directory accesses may create ghost nodes as placeholders for the
		 * directory until a real directory is created there (eg: t5077). In this
		 * case, once the directory is created, we lose the dependency on the ghost
		 * dir and get the actual dependency on the file (or ghost file) in the
		 * directory instead.
		 */
		return 0;
	}
	if(tent_tree_add_dup(root, tent) < 0) {
		return -1;
	}

	return 0;
}

#ifdef _WIN32
#include <windows.h>

#define WINDOWS_TICK 10000000
#define SEC_TO_UNIX_EPOCH 11644473600LL

static struct timespec ticks_to_timespec(long long ticks)
{
	struct timespec ts;
	ts.tv_sec = ticks / WINDOWS_TICK - SEC_TO_UNIX_EPOCH;
	ts.tv_nsec = ticks % WINDOWS_TICK * 100;
	return ts;
}

static int file_set_mtime(struct tup_entry *tent, const char *file)
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	wchar_t widefile[WIDE_PATH_MAX];
	int prefix_len = 4;
	int pos = 0;
	wchar_t *dest;
	wchar_t *tmp;

	dest = widefile;
	/* Everything from the DLL injection is a full path, but we need to
	 * prefix with \\?\ make GetFileAttributesEx work with >260 character
	 * paths.
	 */
	wcscpy(widefile, L"\\\\?\\");
	dest += prefix_len;
	pos += prefix_len;
	MultiByteToWideChar(CP_UTF8, 0, file, -1, dest, WIDE_PATH_MAX - pos);
	widefile[WIDE_PATH_MAX-1] = 0;
	/* Backout the forward-slash conversion used for regex matching. */
	for(tmp=dest; *tmp != 0; tmp++) {
		if(*tmp == '/') {
			*tmp = '\\';
		}
	}
	if(!GetFileAttributesExW(widefile, GetFileExInfoStandard, &data)) {
		fprintf(stderr, "tup error: GetFileAttributesExW(\"%ls\") failed: 0x%08lx\n", widefile, GetLastError());
		return -1;
	}
	if(tup_db_set_mtime(tent, ticks_to_timespec(FILETIME_TO_TICKS(&data.ftLastWriteTime))) < 0)
		return -1;
	return 0;
}

struct timespec win_mtime(struct stat *buf)
{
	return ticks_to_timespec(buf->st_mtime);
}

#else
static int file_set_mtime(struct tup_entry *tent, const char *file)
{
	struct stat buf;
	if(fstatat(tup_top_fd(), file, &buf, AT_SYMLINK_NOFOLLOW) < 0) {
		fprintf(stderr, "tup error: file_set_mtime() fstatat failed.\n");
		perror(file);
		return -1;
	}
	if(S_ISFIFO(buf.st_mode)) {
		fprintf(stderr, "tup error: Unable to create a FIFO as an output file. They can only be used as temporary files.\n");
		return -1;
	}
	if(tup_db_set_mtime(tent, MTIME(buf)) < 0)
		return -1;
	return 0;
}
#endif

static int add_config_files_locked(struct file_info *finfo, struct tup_entry *tent, int full_deps)
{
	struct file_entry *r;
	struct tent_entries root = TENT_ENTRIES_INITIALIZER;

	while(!TAILQ_EMPTY(&finfo->read_list)) {
		r = TAILQ_FIRST(&finfo->read_list);

		if(add_node_to_tree(DOT_DT, r->filename, &root, full_deps) < 0)
			return -1;

		del_file_entry(&finfo->read_list, r);
	}

	/* Don't link to ourself */
	tent_tree_remove(&root, tent);

	if(tup_db_check_config_inputs(tent, &root) < 0)
		return -1;
	free_tent_tree(&root);

	return 0;
}

static int add_parser_files_locked(struct file_info *finfo,
				   struct tent_entries *root, tupid_t vardt,
				   int full_deps)
{
	struct file_entry *r;
	struct mapping *map;
	struct tup_entry *tent;
	struct tent_entries tmproot = TENT_ENTRIES_INITIALIZER;
	struct tent_tree *tt;
	int map_bork = 0;

	while(!TAILQ_EMPTY(&finfo->read_list)) {
		r = TAILQ_FIRST(&finfo->read_list);
		if(add_node_to_tree(DOT_DT, r->filename, &tmproot, full_deps) < 0)
			return -1;
		del_file_entry(&finfo->read_list, r);
	}
	while(!TAILQ_EMPTY(&finfo->var_list)) {
		r = TAILQ_FIRST(&finfo->var_list);

		if(add_node_to_tree(vardt, r->filename, &tmproot, 0) < 0)
			return -1;
		del_file_entry(&finfo->var_list, r);
	}
	RB_FOREACH(tt, tent_entries, &tmproot) {
		if(strcmp(tt->tent->name.s, ".gitignore") != 0)
			if(tent_tree_add_dup(root, tt->tent) < 0)
				return -1;
	}
	free_tent_tree(&tmproot);

	/* TODO: write_list not needed here? */
	while(!TAILQ_EMPTY(&finfo->write_list)) {
		r = TAILQ_FIRST(&finfo->write_list);
		del_file_entry(&finfo->write_list, r);
	}

	while(!TAILQ_EMPTY(&finfo->mapping_list)) {
		map = TAILQ_FIRST(&finfo->mapping_list);

		if(gimme_tent(map->realname, &tent) < 0)
			return -1;
		if(!tent) {
			fprintf(stderr, "tup error: Writing to file '%s' while parsing is not allowed\n", map->realname);
			map_bork = 1;
		}
		del_map(&finfo->mapping_list, map);
	}
	if(map_bork)
		return -1;
	return 0;
}

static struct file_entry *new_entry(const char *filename)
{
	struct file_entry *fent;

	fent = mempool_alloc(&pool);
	if(!fent) {
		return NULL;
	}

	fent->filename = strdup(filename);
	if(!fent->filename) {
		perror("strdup");
		mempool_free(&pool, fent);
		return NULL;
	}
	return fent;
}

void del_file_entry(struct file_entry_head *head, struct file_entry *fent)
{
	TAILQ_REMOVE(head, fent, list);
	free(fent->filename);
	mempool_free(&pool, fent);
}

int handle_rename(const char *from, const char *to, struct file_info *info)
{
	struct file_entry *fent;

	TAILQ_FOREACH(fent, &info->write_list, list) {
		if(name_cmp(fent->filename, from) == 0) {
			free(fent->filename);

			fent->filename = strdup(to);
			if(!fent->filename) {
				perror("strdup");
				return -1;
			}
		}
	}
	TAILQ_FOREACH(fent, &info->read_list, list) {
		if(name_cmp(fent->filename, from) == 0) {
			free(fent->filename);

			fent->filename = strdup(to);
			if(!fent->filename) {
				perror("strdup");
				return -1;
			}
		}
	}

	check_unlink_list(to, &info->unlink_list);
	return 0;
}

void del_map(struct mapping_head *head, struct mapping *map)
{
	TAILQ_REMOVE(head, map, list);
	free(map->tmpname);
	free(map->realname);
	free(map);
}

static void check_unlink_list(const char *filename, struct file_entry_head *u_head)
{
	struct file_entry *fent, *tmp;

	TAILQ_FOREACH_SAFE(fent, u_head, list, tmp) {
		if(name_cmp(filename, fent->filename) == 0) {
			del_file_entry(u_head, fent);
		}
	}
}

static void handle_unlink(struct file_info *info)
{
	struct file_entry *u, *fent, *tmp;

	while(!TAILQ_EMPTY(&info->unlink_list)) {
		u = TAILQ_FIRST(&info->unlink_list);

		TAILQ_FOREACH_SAFE(fent, &info->write_list, list, tmp) {
			if(name_cmp(fent->filename, u->filename) == 0) {
				del_file_entry(&info->write_list, fent);
			}
		}
		TAILQ_FOREACH_SAFE(fent, &info->read_list, list, tmp) {
			if(name_cmp(fent->filename, u->filename) == 0) {
				del_file_entry(&info->read_list, fent);
			}
		}

		del_file_entry(&info->unlink_list, u);
	}
}

static int create_ignored_file(FILE *f, struct file_entry *w)
{
	struct path_element *pel = NULL;
	struct tup_entry *tent;
	struct tup_entry *dtent;
	struct pel_group pg;
	int type = TUP_NODE_FILE;
	tupid_t dt;

	if(get_path_elements(w->filename, &pg) < 0)
		return -1;
	if(pg.pg_flags & PG_OUTSIDE_TUP) {
		type = TUP_NODE_GHOST;
	}

	dt = find_dir_tupid_dt_pg(DOT_DT, &pg, &pel, SOTGV_IGNORE_DIRS, 1);
	if(dt < 0) {
		fprintf(f, "tup error: Unable to create directory tree for ignored file: %s\n", w->filename);
		return -1;
	}
	if(!pel) {
		fprintf(f, "tup internal error: create_ignored_file() didn't get a final pel pointer for file: %s\n", w->filename);
		return -1;
	}
	if(tup_entry_add(dt, &dtent) < 0) {
		fprintf(f, "tup internal error: Unable to add entry for tupid %lli\n", dt);
		return -1;
	}
	if(tup_db_select_tent_part(dtent, pel->path, pel->len, &tent) < 0) {
		return -1;
	}
	if(tent && tent->type == TUP_NODE_GENERATED) {
		fprintf(f, "tup error: Unable to exclude a generated file: ");
		print_tup_entry(f, tent);
		fprintf(f, "\n");
		return -1;
	}
	tent = tup_db_create_node_part(dtent, pel->path, pel->len, type, -1, NULL);
	if(!tent) {
		fprintf(f, "tup internal error: Unable to create node for file '%.*s' relative to directory: ", pel->len, pel->path);
		print_tup_entry(f, dtent);
		fprintf(f, "\n");
		return -1;
	}
	free_pel(pel);
	return 0;
}

static int update_write_info(FILE *f, tupid_t cmdid, struct file_info *info,
			     int *warnings, enum check_type_t check_only)
{
	struct file_entry *w;
	struct file_entry *r;
	struct file_entry *tmp;
	struct tup_entry *tent;
	struct tent_entries root = TENT_ENTRIES_INITIALIZER;
	int write_bork = 0;

	while(!TAILQ_EMPTY(&info->write_list)) {
		tupid_t newdt;
		struct path_element *pel = NULL;
		struct pel_group pg;
		struct tup_entry *match = NULL;

		w = TAILQ_FIRST(&info->write_list);

		if(get_path_elements(w->filename, &pg) < 0)
			return -1;
		if(pg.pg_flags & PG_HIDDEN) {
			if(warnings) {
				fprintf(f, "tup warning: Writing to hidden file '%s'\n", w->filename);
				(*warnings)++;
			}
			del_pel_group(&pg);
			goto out_skip;
		}

		if(exclusion_match(f, &info->exclusion_root, w->filename, &match) < 0)
			return -1;
		if(match) {
			if(create_ignored_file(f, w) < 0) {
				fprintf(f, "tup error: Failed to create ignored file. The filename '%s' matched an exclusion pattern: ", w->filename);
				print_tup_entry(f, match);
				fprintf(f, "\n");
				return -1;
			}
			goto out_skip;
		}

		/* Remove duplicate write entries */
		TAILQ_FOREACH_SAFE(r, &info->write_list, list, tmp) {
			if(r != w && (name_cmp(w->filename, r->filename) == 0)) {
				del_file_entry(&info->write_list, r);
			}
		}

		tent = NULL;
		newdt = find_dir_tupid_dt_pg(DOT_DT, &pg, &pel, SOTGV_NO_GHOST, 0);
		del_pel_group(&pg);
		if(newdt > 0) {
			struct tup_entry *dtent;
			if(tup_entry_add(newdt, &dtent) < 0)
				return -1;
			if(!pel) {
				fprintf(f, "tup internal error: find_dir_tupid_dt_pg() in write_files() didn't get a final pel pointer for file: %s\n", w->filename);
				return -1;
			}

			if(tup_db_select_tent_part(dtent, pel->path, pel->len, &tent) < 0)
				return -1;
			free_pel(pel);
		}
		if(!tent) {
			struct mapping *map;

			fprintf(f, "tup error: File '%s' was written to, but is not in .tup/db. You probably should specify it as an output\n", w->filename);
			write_bork = 1;
			if(info->do_unlink) {
				fprintf(f, " -- Delete: %s\n", w->filename);
				unlink(w->filename);
			}

			TAILQ_FOREACH(map, &info->mapping_list, list) {
				if(strcmp(map->realname, w->filename) == 0) {
					del_map(&info->mapping_list, map);
					break;
				}
			}
		} else {
			struct mapping *map;
			int mapping_set = 0;

			if(tent_tree_add_dup(&root, tent) < 0)
				return -1;

			TAILQ_FOREACH(map, &info->mapping_list, list) {
				if(strcmp(map->realname, w->filename) == 0) {
					map->tent = tent;
					mapping_set = 1;
				}
			}
			if(!mapping_set) {
				map = malloc(sizeof *map);
				if(!map) {
					perror("malloc");
					return -1;
				}
				map->realname = strdup(w->filename);
				if(!map->realname) {
					perror("strdup");
					return -1;
				}
				map->tmpname = strdup(w->filename);
				if(!map->tmpname) {
					perror("strdup");
					return -1;
				}
				map->tent = tent;
				TAILQ_INSERT_TAIL(&info->mapping_list, map, list);
			}
		}

out_skip:
		del_file_entry(&info->write_list, w);
	}

	if(tup_db_check_actual_outputs(f, cmdid, &root, &info->output_root, &info->mapping_list, &write_bork, info->do_unlink, check_only==CHECK_SUCCESS) < 0)
		return -1;

	while(!TAILQ_EMPTY(&info->mapping_list)) {
		struct mapping *map;

		map = TAILQ_FIRST(&info->mapping_list);

		/* TODO: strcmp only here for win32 support */
		if(strcmp(map->tmpname, map->realname) != 0) {
			if(renameat(tup_top_fd(), map->tmpname, tup_top_fd(), map->realname) < 0) {
				perror(map->realname);
				fprintf(f, "tup error: Unable to rename temporary file '%s' to destination '%s'\n", map->tmpname, map->realname);
				write_bork = 1;
			}
		}
		if(map->tent) {
			/* tent may not be set (in the case of hidden files) */
			if(file_set_mtime(map->tent, map->realname) < 0)
				return -1;
		}
		del_map(&info->mapping_list, map);
	}

	free_tent_tree(&root);
	if(write_bork)
		return -1;

	return 0;
}

static int update_read_info(FILE *f, tupid_t cmdid, struct file_info *info,
			    int full_deps, tupid_t vardt,
			    int *important_link_removed)
{
	struct file_entry *r;
	struct tent_entries root = TENT_ENTRIES_INITIALIZER;

	while(!TAILQ_EMPTY(&info->read_list)) {
		struct tup_entry *match = NULL;
		r = TAILQ_FIRST(&info->read_list);

		if(exclusion_match(f, &info->exclusion_root, r->filename, &match) < 0)
			return -1;
		if(!match) {
			if(add_node_to_tree(DOT_DT, r->filename, &root, full_deps) < 0)
				return -1;
		}
		del_file_entry(&info->read_list, r);
	}

	while(!TAILQ_EMPTY(&info->var_list)) {
		r = TAILQ_FIRST(&info->var_list);

		if(add_node_to_tree(vardt, r->filename, &root, 0) < 0)
			return -1;
		del_file_entry(&info->var_list, r);
	}

	tent_tree_copy(&root, &info->used_groups_root);

	if(tup_db_check_actual_inputs(f, cmdid, &root, &info->sticky_root, &info->normal_root, &info->group_sticky_root, &info->output_root, important_link_removed) < 0)
		return -1;
	free_tent_tree(&root);
	return 0;
}
