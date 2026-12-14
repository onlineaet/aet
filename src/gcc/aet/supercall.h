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


#ifndef __GCC_SUPER_CALL_H__
#define __GCC_SUPER_CALL_H__

#include "nlib.h"
#include "aetmangle.h"
#include "c-aet.h"
#include "classinfo.h"
#include "aetparser.h"
#include "classfunc.h"


typedef struct _SuperCall SuperCall;
/* --- structures --- */
struct _SuperCall
{
   AetParser *parser;
   NHashTable *fieldsTable;
   //调用super$->xxx 可能出错，应为funcAddress元素可能是空的。调用点的信息，在对象初始化时检查。
   NHashTable *recordErrorTable;
   NPtrArray *parentDeviceDeclArray;
   //需要二次编译
   struct{
      char *sysName[50];//类名
      int   count;
      char *cFile;
      char *oFile;
   }recordData;
   char *allFuncTable;
};

SuperCall *super_call_new();
tree       super_call_parser_at_postfix_expression(SuperCall *self,ClassName *className);
//第三版
tree       super_call_replace_super_call(SuperCall *self,location_t expr_loc,vec<tree, va_gc> *exprlist,ClassFunc *func);
char      *super_call_get_save(SuperCall *self);
//在middlefile.c调用保存在xxx.collect.o中生成的super调用生成的父类信赖类及cfile.ofile
NPtrArray *super_call_create_array(char *buffer);
void       super_call_create_second_compile_file(NPtrArray **arrays,int aLen,
               int infoPos,char *aegprogs,char *objectRootPath);
int        super_call_get_seond_compile_file (char *objectRootPath,char **ret);
void       super_call_rewrite_second_compile_file (char *objectRootPath,char **newFiles,int count);

#endif



