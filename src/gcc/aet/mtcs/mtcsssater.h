/*
 * Copyright (C) 2026  zclei
 * This file is part of AET.

 * AET is free software; you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 3, or (at your option) any later
 * version.

 * AET is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.

 * You should have received a copy of the GNU General Public License
 * along with GCC Exception along with this program; see the file COPYING3.
 * If not see <http://www.gnu.org/licenses/>.
 * AET was originally developed  by the onlineaet@163.com
 */

#ifndef __GCC_MTCS_SSA_TER__
#define __GCC_MTCS_SSA_TER__

#include "../nlib.h"
#include "mtcscomponent.h"

typedef struct _MtcsSsaTer  MtcsSsaTer;
struct _MtcsSsaTer
{
   MtcsComponent parent;
   bitmap_obstack ter_bitmap_obstack;

};

MtcsSsaTer *mtcs_ssa_ter_new(MtcsMode *mtcsMode);
//原型 find_replaceable_exprs tree-ssa-ter.h  tree-ssa-ter.cc
bitmap mtcs_ssa_ter_find_replaceable_exprs (MtcsSsaTer *self,void *map);

#endif
