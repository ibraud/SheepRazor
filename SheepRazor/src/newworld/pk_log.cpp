/*
 *  pk_log.cpp - the pseudo-kernel's trace (PK_LOG=FILE)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sysdeps.h"

#include "pk_internal.h"

static FILE *pk_log_file = NULL;

static void pk_log_open(void)
{
	static bool tried = false;
	if (tried)
		return;
	tried = true;
	const char *path = getenv("PK_LOG");
	if (path && *path)
		pk_log_file = fopen(path, "w");
}

bool pk_log_enabled(void)
{
	pk_log_open();
	return pk_log_file != NULL;
}

void pk_vlog(const char *fmt, va_list args)
{
	if (!pk_log_enabled())
		return;
	vfprintf(pk_log_file, fmt, args);
	fflush(pk_log_file);
}

void pk_log(const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	pk_vlog(fmt, args);
	va_end(args);
}
