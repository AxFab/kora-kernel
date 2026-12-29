/*
 *      This file is part of the KoraOS project.
 *  Copyright (C) 2015  <Fabien Bavent>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU Affero General Public License as
 *  published by the Free Software Foundation, either version 3 of the
 *  License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Affero General Public License for more details.
 *
 *  You should have received a copy of the GNU Affero General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   - - - - - - - - - - - - - - -
 */
#ifndef __KERNEL_FCNTL_H
#define __KERNEL_FCNTL_H 1


#if !defined KORA_KRN && !defined KORA_KMOD

#include <fcntl.h>

/* macOS defines it or not depending on the headers included before, so the files
 * wouldn't agree on the value. Use our own, it's never given to the host. */
#undef O_NOFOLLOW
#define O_NOFOLLOW 0x40000000

#else

#include <bits/io.h>

#endif

#endif /* __KERNEL_FCNTL_H */
