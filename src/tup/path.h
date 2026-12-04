/* vim: set ts=8 sw=8 sts=8 noet tw=78:
 *
 * tup - A file-based build system
 *
 * Copyright (C) 2009-2026  Mike Shal <marfey@gmail.com>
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

#ifndef tup_path_h
#define tup_path_h

#include "tupid.h"
#include "tupid_tree.h"

#define TUP_DIR_SIGNATURE_SIZE 32

const char *tup_project_relative_path(const char *path);
void tup_dir_signature_add(unsigned char signature[TUP_DIR_SIGNATURE_SIZE], const char *name, unsigned char type);
struct tent_entries;
int tup_dir_signature_add_path(unsigned char signature[TUP_DIR_SIGNATURE_SIZE], const char *dir,
			       const char *name, unsigned char type, struct tent_entries *exclusions);
int tup_dir_signature(const char *path, unsigned char signature[TUP_DIR_SIGNATURE_SIZE],
		      struct tent_entries *exclusions);

int watch_path(tupid_t dt, const char *file,
	       int (*callback)(tupid_t newdt, const char *file, int *skip));
int tup_scan(void);
int tup_external_scan(void);

#endif
