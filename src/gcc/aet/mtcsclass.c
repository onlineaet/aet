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
#include "function.h"
#include "tree.h"
#include "timevar.h"
#include "stringpool.h"
#include "cgraph.h"
#include "attribs.h"
#include "stor-layout.h"
#include "varasm.h"
#include "trans-mem.h"
#include "c-family/c-pragma.h"
#include "gcc-rich-location.h"
#include "c-family/c-common.h"
#include "tree-iterator.h"

#include "c/c-tree.h"
#include "c-family/name-hint.h"
#include "c-family/known-headers.h"
#include "c-family/c-spellcheck.h"
#include "c-aet.h"
#include "../libcpp/internal.h"
#include "c/c-parser.h"
#include "c/gimple-parser.h"
#include "opts.h"

#include "../libcpp/include/cpplib.h"
#include "aet-c-parser-header.h"
#include "aetutils.h"
#include "classmgr.h"
#include "mtcsclass.h"
#include "aetinfo.h"
#include "aetprinttree.h"
#include "classutil.h"
#include "genericutil.h"
#include "genericmodel.h"
#include "genericimpl.h"
#include "classfunc.h"
#include "funcmgr.h"

static void mtcsClassInit(MtcsClass *self)
{

}

#define AOBJECT_MEMBER_REFCOUNT "refCount"
/**
 * 替换AObject的缺省构造方法
 * 源代码是：
 *  AObject(){
      refCount=1;
   }
   注意构造函数的返回值是AObject *,所以这里用 COMPOUND_EXPR 可以表示返回值
   (self->refCount,self);
 */
static tree replaceAObjectCtorCall(location_t loc,tree call)
{
   tree arg0 = CALL_EXPR_ARG(call, 0);
   tree  selfref=build_indirect_ref (loc,arg0,RO_ARROW);
   tree ifaceVarName=get_identifier(AOBJECT_MEMBER_REFCOUNT);
   tree lhs = build_component_ref (loc,selfref,ifaceVarName, loc,loc);
   tree rhs = build_int_cst(TREE_TYPE(lhs), 1);
   tree resultAssign = build2_loc(loc, MODIFY_EXPR,TREE_TYPE(lhs),lhs,rhs);
   /* 保留原 CALL_EXPR 的返回值类型 */
   tree result = build2_loc(loc,COMPOUND_EXPR,TREE_TYPE(call),resultAssign,arg0);
   return resultAssign;
}

static tree replaceUnrefCall(location_t loc,tree call)
{
   tree arg0 = CALL_EXPR_ARG(call, 0);
   tree selfref = arg0;
   if(TREE_CODE(selfref)==NOP_EXPR)
      selfref = TREE_OPERAND(selfref,0);
   ClassInfo *info = class_mgr_get_class_info_by_type(class_mgr_get(),TREE_TYPE(selfref));
   n_debug("mtcsclass.c replaceUnrefCall 00 %p %s\n",info,info->className.sysName);
   //aet_print_tree(selfref);
   ClassFunc *unrefFunc = func_mgr_get_device_unref(func_mgr_get(),&info->className);
   n_debug("mtcsclass.c replaceUnrefCall 11 %s\n",unrefFunc->orgiName);
   //aet_print_tree(unrefFunc->fieldDecl);
   //aet_print_tree(unrefFunc->fromImplDefine);

   tree fieldname=get_identifier(unrefFunc->mangleFunName);
   tree indirect=build_indirect_ref (loc,selfref,RO_ARROW);
   tree compref = build_component_ref (loc,indirect,fieldname, loc,loc);

   vec<tree, va_gc> *parms;
   parms = make_tree_vector ();
   vec_safe_push(parms,selfref);
   tree newCallExpr = c_build_function_call_vec (loc, vNULL, compref,parms, NULL);

   release_tree_vector (parms);
   n_debug("mtcsclass.c replaceUnrefCall 22 %p\n",info);
   //aet_print_tree(newCallExpr);
   return newCallExpr;
}

/**
 * 在设备函数或核函数中调用AObject的方法
 * 被替换为:
 * 1.调用构造方法 转化为 self->refCount = 1,因为现在的AObject(){...}就只有这条赋值语句。
 */
tree mtcs_class_call_replace(MtcsClass *self,location_t loc,tree call,ClassFunc *classFunc)
{
   if((class_func_is_ctor(classFunc) || !strcmp(classFunc->orgiName,"unref"))
         && call_expr_nargs(call)==1
         && !strcmp(classFunc->className->userName,AET_ROOT_OBJECT)){
      if(class_func_is_ctor(classFunc)){
         n_debug("调用AObject中的构造函数，被替换为 self->refCount = 1\n");
         tree refcount = replaceAObjectCtorCall (loc,call);
         return refcount;
      }else if(!strcmp(classFunc->orgiName,"unref")){
         n_debug("mtcs_class_call_replace---替换unref %s\n",classFunc->mangleFunName);
         tree fn = CALL_EXPR_FN(call);
         if(TREE_CODE(fn) == COMPONENT_REF){
            return replaceUnrefCall(loc,call);
         }else{
            aet_print_tree_skip_debug(call);
            n_error("不支持的调用类型");
         }
      }
   }
   return NULL_TREE;
}


MtcsClass *mtcs_class_new()
{
   MtcsClass *self = n_slice_alloc0 (sizeof(MtcsClass));
   mtcsClassInit(self);
   self->parser = aet_parser_get();
   return self;
}


