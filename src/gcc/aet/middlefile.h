/*
   Copyright (C) 2022 guiyang wangyong co.,ltd.

This file is part of AET.

AET is free software; you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free
Software Foundation; either version 3, or (at your option) any later
version.

AET is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or
FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
for more details.

You should have received a copy of the GNU General Public License
along with GCC Exception along with this program; see the file COPYING3.
If not see <http://www.gnu.org/licenses/>.
AET was originally developed  by the zclei@sina.com at guiyang china .
*/

#ifndef __GCC_MIDDLE_FILE_H__
#define __GCC_MIDDLE_FILE_H__

#include "nlib.h"
#include "c-aet.h"
#include "classinfo.h"


typedef struct _MiddleFile MiddleFile;
/* --- structures --- */
struct _MiddleFile
{
   char *compileParam;
   NPtrArray **arrays;
};

MiddleFile  *middle_file_get();
char        *middle_file_decode(char *value,int size);
void         middle_file_save_note(MiddleFile *self);
void         middle_file_delete_collect_file(MiddleFile *self);
void         middle_file_collect(MiddleFile *self,const char *content);


#endif


