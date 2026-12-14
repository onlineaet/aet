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

#include "config.h"
#include <cstdio>
#define INCLUDE_UNIQUE_PTR
#define INCLUDE_MEMORY
#include "system.h"
#include "coretypes.h"
#include "target.h"
#include "c-family/c-pragma.h"
#include "opts.h"
#include "c/c-tree.h"
#include "c/c-parser.h"
#include "stringpool.h"
#include "aet-c-parser-header.h"

#include "aetutils.h"
#include "c-aet.h"
#include "aetinfo.h"
#include "varmgr.h"
#include "aetprinttree.h"
#include "classmgr.h"
#include "classutil.h"
#include "classparser.h"
#include "makefileparm.h"
#include "ifaceimpl.h"
#include "aetlib.h"
#include "accesscontrols.h"
#include "middlefile.h"

#define SPERATOR "$#@"

static void ifaceImplInit(IfaceImpl *self)
{
   self->count = 0;
}

/**
 * CLASS_IFACE_INFO_START:
aet_main_ASourceMgr
aet_main_ASourceMgr:aet_main_EventMgr:_Z07destroyEPv
aet_main_ASourceMgr:aet_main_EventMgr:_Z011setPriorityEPvw
aet_main_ASourceMgr:aet_main_EventMgr:_Z012setReadyTimeEPvx
aet_main_ASourceMgr:aet_main_EventMgr:_Z07getTimeEv
CLASS_IFACE_INFO_END:
 */
char *iface_impl_check(IfaceImpl *self)
{
   ClassMgr *classMgr=class_mgr_get();
   NString *codes=classMgr->ifaceCheckCodes;
   if(codes->len==0){
       return NULL;
   }
   NString *ret=n_string_new(codes->str);
   return n_string_free(ret,FALSE);
}

/**
 * 映射如下字符串
 * Txs
 * TFirst debug_AObject
 * Abc:_Z07setdataEv
 */
typedef struct _NeedCheckInfo
{
   char *sysName;
   char **extendsClass;
   int extendsClassCount;
   char **checkIface;
   int checkCount;
}NeedCheckInfo;


static void freeNeedCheckInfo(NeedCheckInfo *info)
{
   if(!info)
      return;
   n_free(info->sysName);
   n_strfreev(info->extendsClass);
   int i;
   for(i=0;i<info->checkCount;i++)
      free(info->checkIface[i]);
   n_free(info->checkIface);
   n_slice_free(NeedCheckInfo,info);

}

static NeedCheckInfo *createNeedInfo(char *str)
{
    char **items=n_strsplit(str,"\n",-1);
    int checkIfaceCount=n_strv_length(items)-2;
    NeedCheckInfo *info=n_slice_new0(NeedCheckInfo);
    info->sysName=n_strdup(items[0]);
    info->extendsClass=n_strsplit(items[1]," ",-1);
    info->extendsClassCount=n_strv_length(info->extendsClass);
    int checkCount=n_strv_length(items)-2;
    info->checkIface=xmalloc(sizeof(char*)*checkCount);
    int i;
    for(i=0;i<checkCount;i++)
       info->checkIface[i]=n_strdup(items[i+2]);
    info->checkCount=checkCount;
    n_strfreev(items);
    return info;
}

/**
 * 在本项目中检查接口是否实现
 * compare参数格式:
 * TFirst:Abc:_Z07setdataEv  实现的接口所在类+接口+接口方法
 */
static nboolean checkIfaceImpl(char *compare,NPtrArray *local,char *lib)
{
   int i;
   if(local){
      int len=local->len;
      for(i=0;i<len;i++){
         char *funcInfo=n_ptr_array_index(local,i);
         if(strstr(funcInfo,compare))
            return TRUE;
      }
   }
   //库中是否有字匹配字符串 TFirst:Abc:_Z07setdataEv
   return strstr(lib,compare)?TRUE:FALSE;
}

static void findImpl( NeedCheckInfo *info,NPtrArray *locaIfaceInfo,char *libIfaceInfo,NString *errorCodes)
{
   int i,j;
   for(i=0;i<info->checkCount;i++){
      char *ifaceMethod=info->checkIface[i];//检查类item[0]是否实现接口方法 items[j+2]
      if(!ifaceMethod || strlen(ifaceMethod)==0)
         continue;
      nboolean find=FALSE;
      for(j=0;j<info->extendsClassCount;j++){
         char compare[512];
         sprintf(compare,"%s:%s",info->extendsClass[j],ifaceMethod);
         if(checkIfaceImpl(compare,locaIfaceInfo,libIfaceInfo)){
            find=TRUE;
            break;
         }
      }
      if(!find){
         n_string_append_printf(errorCodes, "类 %s 必须实现继承的接口方法 %s 。\n",info->sysName,ifaceMethod);
      }
   }
}

//原型 middle_file_func_check
void iface_impl_valid(IfaceImpl *self,NPtrArray **arrays,int aLen,int needCheckPos,int infoPos)
{
   if(aLen==0)
      return;
   NPtrArray *needCheckInfo=n_ptr_array_new();
   NPtrArray *locaIfaceInfo=n_ptr_array_new();
   int i,j;
   for(i=0;i<aLen;i++){
      NPtrArray **as=(NPtrArray **)arrays[i];
      NPtrArray *ifaceNeedCheck = as[needCheckPos];
      NPtrArray *ifaceInfo = as[infoPos];
      if(ifaceNeedCheck && ifaceNeedCheck->len>0){
         for(j=0;j<ifaceNeedCheck->len;j++)
            n_ptr_array_add(needCheckInfo,n_ptr_array_index(ifaceNeedCheck,j));
      }

      if(ifaceInfo && ifaceInfo->len>0){
         for(j=0;j<ifaceInfo->len;j++)
            n_ptr_array_add(locaIfaceInfo,n_ptr_array_index(ifaceInfo,j));
      }
   }

   if(needCheckInfo->len==0){
      //printf("本次编译不需要检查类接口实现 iface_impl_valid。\n");
      n_ptr_array_unref(needCheckInfo);
      return;
   }
   char  *libIfaceInfo = aet_lib_get_class_iface_impl_info(aet_lib_get());
   NString *errorCodes=n_string_new("");
   int errorCount=1;
   for(i=0;i<needCheckInfo->len;i++){
      char *check=n_ptr_array_index(needCheckInfo,i);
      NeedCheckInfo *info=createNeedInfo(check);
      findImpl(info,locaIfaceInfo,libIfaceInfo,errorCodes);
      freeNeedCheckInfo(info);
   }
   if(errorCodes->len>0){
      fatal_error(0,errorCodes->str);
   }
   n_ptr_array_unref(locaIfaceInfo);
   n_ptr_array_unref(needCheckInfo);
}

////////////////////新实现-------------只需要 Iface.class方法--------------------
/**
 * 创建接口getClass的函数声明
 */
static tree createIfaceGetClassFunction(IfaceImpl *self,location_t loc,ClassName *className,char *funName)
{
   ClassInfo *info = class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   gcc_assert(class_info_is_interface(info));
   tree ifaceRecord=lookup_name(get_identifier(className->sysName));
   tree param_type_list = NULL;
   //第一个参数 类型是 Iface *
   tree parm1=build_pointer_type(TREE_TYPE(ifaceRecord));
   param_type_list = tree_cons (NULL_TREE, parm1, param_type_list);
   //结束参数
   param_type_list = tree_cons (NULL_TREE, void_type_node, param_type_list);//在函数声明的最后一个参数必须是void_type_node

   param_type_list = nreverse (param_type_list);
   tree aclassRecord=lookup_name(get_identifier(AET_ROOT_CLASS));
   tree rtntype=build_pointer_type(TREE_TYPE(aclassRecord));
   tree fntype = build_function_type (rtntype, param_type_list);
   tree fndecl = build_decl (loc, FUNCTION_DECL, get_identifier(funName), fntype);
   TREE_STATIC (fndecl) = 1;
   DECL_ARTIFICIAL (fndecl) = 1;
   TREE_PUBLIC (fndecl) = 0;
   DECL_CONTEXT (fndecl) = NULL_TREE;
   //pushdecl (fndecl); 不能调用 pushdecl否则出undefined reference to `_TSecond__superFuncAddressArray'
   c_c_decl_bind_file_scope(fndecl);//放在file_scope，c_c_decl_bind_file_scope是增加的,原本没有
   finish_decl (fndecl, loc, NULL_TREE,NULL_TREE, NULL_TREE);
   return fndecl;
}

static inline void createIfaceAClassFuncName(char *name,char *sysName)
{
   sprintf(name,"_%s_get_class",sysName);
}

/**
 * 获取接口实现AClass的函数声明
 */
tree iface_impl_get_aclass_decl(IfaceImpl *self,location_t loc,ClassName *className)
{
   ClassInfo *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   tree fndecl = NULL_TREE;
   gcc_assert(class_info_is_interface(info));

   //接口调用Iface.class
   char funcName[256];
   createIfaceAClassFuncName(funcName,className->sysName);
   fndecl=lookup_name(get_identifier(funcName));
   if(!fndecl)
      fndecl = createIfaceGetClassFunction(self,loc,className,funcName);
   return fndecl;
}

/**
 * 加入要编译的接口get_class
 */
void iface_impl_add_aclass_impl(IfaceImpl *self,ClassName *className)
{
   int i;
   for(i=0;i<self->count;i++){
      if(strcmp(self->ifaces[i],className->sysName)==0)
         return;
   }
   self->ifaces[self->count] = n_strdup(className->sysName);
   self->count++;
   makefile_parm_insert_iface_aclass_impl(makefile_parm_get());
}

void iface_imple_compile_aclass(IfaceImpl *self)
{
   ClassParser *classParser=class_parser_get();
   ClassBuild *classBuild = classParser->classBuild;
   NString *codes=n_string_sized_new(512);
   int i;
   for(i=0;i<self->count;i++){
      ClassName *className = class_mgr_get_class_name_by_sys(class_mgr_get(),self->ifaces[i]);
      char funcName[256];
      createIfaceAClassFuncName(funcName,className->sysName);
      char *define = class_build_create_get_aclass_codes_for_iface(classBuild,className,funcName);
      n_string_append(codes,define);
      n_string_append(codes,"\n");
   }
  // printf("编译实现---iface aclass:%s\n",codes->str);
   aet_utils_add_token_free(parse_in,codes->str,codes->len);
   n_string_free(codes,FALSE);

   for(i=0;i<self->count;i++){
      n_free(self->ifaces[i]);
      self->ifaces[i] = NULL;
   }
   self->count = 0;

}

IfaceImpl *iface_impl_get()
{
   static IfaceImpl *singleton = NULL;
   if (!singleton){
      singleton =n_slice_alloc0 (sizeof(IfaceImpl));
      ifaceImplInit(singleton);
   }
   return singleton;
}
