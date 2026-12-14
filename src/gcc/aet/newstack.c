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
#include "attribs.h"
#include "c-family/c-pragma.h"
#include "c-family/c-common.h"
#include "tree-iterator.h"

#include "c/c-tree.h"
#include "../libcpp/internal.h"
#include "c/c-parser.h"
#include "aet-c-parser-header.h"

#include "aetutils.h"
#include "classmgr.h"
#include "aetinfo.h"
#include "c-aet.h"
#include "aetprinttree.h"
#include "aetprinttoken.h"
#include "genericimpl.h"
#include "newstack.h"
#include "classutil.h"
#include "genericutil.h"
#include "blockmgr.h"
#include "genericinfo.h"

static void newStackInit(NewStack *self)
{
      ((NewStrategy*)self)->nest=0;
}

/**
 * 是不是非指针类型的对象变量。
 */
static nboolean isUnpointerClass(tree var)
{
    tree type=TREE_TYPE(var);
    if(TREE_CODE(type)!=RECORD_TYPE)
      return FALSE;
   tree next=TYPE_NAME(type);
   if(TREE_CODE(next)!=TYPE_DECL)
      return FALSE;
   tree decl=DECL_NAME(next);
   char *sysClassName=IDENTIFIER_POINTER(decl);
   ClassName *className=class_mgr_get_class_name_by_sys(class_mgr_get(),sysClassName);
   if(className==NULL)
      return FALSE;
   return TRUE;
}

static void setInitGlobalVar(NewStack *self,tree var,ClassName *className)
{
   char *varName=IDENTIFIER_POINTER(DECL_NAME(var));
   struct timeval tv;
   gettimeofday (&tv, NULL);
   long local_tick = (unsigned) tv.tv_sec * 1000 + tv.tv_usec / 1000;
   long randNumber=local_tick+rand ();
   char ctorName[255];
   sprintf(ctorName,"%s_%s_%ld",className->sysName,varName,randNumber);
   NString *codes=n_string_new("");
   if(!current_function_decl){
      n_string_append_printf(codes,"static __attribute__((destructor)) void %s_dctor()\n",ctorName);
      n_string_append(codes,"{\n");
      n_string_append_printf(codes,"(&%s)->unref();\n",varName);
      n_string_append(codes,"}\n");
      n_string_append_printf(codes,"static __attribute__((constructor)) void %s_ctor()\n",ctorName);
      n_string_append(codes,"{\n");
      new_strategy_new_object_from_stack((NewStrategy *)self,var,className,codes);
      //不能加因为_cpp_pop_buffer 会把最后一个}省略了 n_string_append(codes,"}\n");//结否constructor函数
   }else{
      n_string_append(codes,"{\n");
      new_strategy_new_object_from_stack((NewStrategy *)self,var,className,codes);
   }
   n_string_append(codes,"}\n");
   location_t ctorLoc= c_aet_get_ctor_location(var);
   if(ctorLoc==0){
      error_at(input_location,"newstatck.c中的setInitGlobalVar 不应该出现的错误，构造函数的位置是零，报告此错误。");
      n_string_free(codes,TRUE);
      return ;
   }
   aet_utils_add_token_with_location(parse_in,codes->str,codes->len,ctorLoc);
   n_debug("setInitGlobalVar 源代码:\n%s\n",codes->str);
   n_string_free(codes,FALSE);
}

static void setInitLocalStaticVar(NewStack *self,tree var,ClassName *className)
{
   char *varName=IDENTIFIER_POINTER(DECL_NAME(var));
   NString *codes=n_string_new("");
   n_string_append(codes,"if(");
   n_string_append_printf(codes,"((%s *)(&%s))",AET_ROOT_OBJECT,varName);
   n_string_append(codes,"->refCount<=0){\n");
   new_strategy_new_object_from_stack((NewStrategy *)self,var,className,codes);
   n_string_append(codes,"}\n");
   aet_utils_add_token_free(parse_in,codes->str,codes->len);
   n_debug("setInitLocalStaticVar 源代码:\n%s\n",codes->str);
   n_string_free(codes,FALSE);
}

static void setInitLocalVar(NewStack *self,tree var,ClassName *className)
{
   char *varName=IDENTIFIER_POINTER(DECL_NAME(var));
   NString *codes=n_string_sized_new(512);
   n_string_append(codes,"{\n");
   new_strategy_new_object_from_stack((NewStrategy *)self,var,className,codes);
   n_string_append(codes,"}\n");
   location_t ctorLoc= c_aet_get_ctor_location(var);
   if(ctorLoc==0){
      error_at(input_location,"newstatck.c中的setInitLocalVar 不应该出现的错误，构造函数的位置是零，报告此错误。");
      return ;
   }
   aet_utils_add_token_with_location(parse_in,codes->str,codes->len,ctorLoc);
   n_debug("newstack setInitLocalVar 源代码:\n%s\n",codes->str);
   n_string_free(codes,FALSE);
}

static void setVarProperties(NewStack *self,NewObjectType varType)
{
   c_parser *parser=((NewStrategy *)self)->parser->parser;
   new_strategy_set_var_type((NewStrategy*)self,varType);
}

/**
 * 加入变量退出作用域后的清理表达式
 * 调用 obj->unref()
 */
static void addCleanup(NewStack *self,location_t loc,tree decl)
{
   tree ceanupExpr;
   /* 变量decl转成指针*/
   tree var = build_unary_op (loc, ADDR_EXPR, decl, false);
   if(!(((NewStrategy *)self)->parser->isAet && mtcs_info_get_func_type(current_function_decl)!=MTCS_FUNC_NOT))
      ceanupExpr = class_util_build_unref_call(loc, var);
   else
      ceanupExpr = class_util_build_unref_call_for_device(loc, var);

   TREE_USED (decl) = 1;
   push_cleanup (decl, ceanupExpr, false);
}

static nboolean initObject(NewStack *self,tree var)
{
   c_parser *parser=((NewStrategy *)self)->parser->parser;
   if(!VAR_P(var))
      return FALSE;
   int external= DECL_EXTERNAL(var);
   int isPublic= TREE_PUBLIC(var);
   int isStatic=TREE_STATIC(var);
   char *declName=IDENTIFIER_POINTER(DECL_NAME(var));
   tree scpe =DECL_CONTEXT(var);
   nboolean re=isUnpointerClass(var);
   //printf("new_stack_check 00 var is name:%s isExternal:%d isPublic:%d isStatic:%d isUnpointerClass:%d\n",declName,external,isPublic,isStatic,re);
   if(!re)
      return FALSE;
   int isFileStatic=0;
   if(!isPublic && isStatic && (scpe==NULL || scpe==NULL_TREE || scpe==error_mark_node)){
      //检查
      isFileStatic=1;
   }
   char *sysClassName=class_util_get_class_name/*!class_util_get_class_name_by_record*/(TREE_TYPE(var));
   ClassName *className=class_mgr_clone_class_name(class_mgr_get(),sysClassName);
   new_strategy_add_new((NewStrategy*)self,className,declName);
   c_aet_set_create_method(var,CREATE_OBJECT_METHOD_STACK);//因该不需要了
   if(isPublic || isFileStatic){
      setInitGlobalVar(self,var,className);
      n_debug("new_stack_check 11 全局变量 var is name:%s className:%s isExternal:%d isPublic:%d isStatic:%d isFileStatic:%d\n",
            declName,className->sysName,external,isPublic,isStatic,isFileStatic);
      setVarProperties(self,NEW_OBJECT_GLOBAL);
      return TRUE;
   }else{
      if(isStatic){
         setInitLocalStaticVar(self,var,className);
         n_debug("new_stack_check 22 局部静态变量 var is name:%s className:%s isExternal:%d isPublic:%d isStatic:%d\n",
                  declName,className->sysName,external,isPublic,isStatic);
         setVarProperties(self,NEW_OBJECT_LOCAL_STATIC);
         return TRUE;
      }else{
         addCleanup(self,DECL_SOURCE_LOCATION(var),var);
         setInitLocalVar(self,var,className);
         n_debug("new_stack_check 33 局部变量 var is name:%s className:%s isExternal:%d isPublic:%d isStatic:%d\n",
                  declName,className->sysName,external,isPublic,isStatic);
         setVarProperties(self,NEW_OBJECT_LOCAL);
         return TRUE;
      }
   }
   return FALSE;
}

/**
 * 调用构造函数完成了
 */
void  new_stack_finish(NewStack *self)
{
   c_parser *parser=((NewStrategy *)self)->parser->parser;
   ClassName *className=new_strategy_get_class_name((NewStrategy*)self);
   char *varName=new_strategy_get_var_name((NewStrategy*)self);
   NewObjectType varType=new_strategy_get_var_type((NewStrategy*)self);
   if(((NewStrategy*)self)->nest==0){
      n_warning("new_stack_finish 没有初始化变量 返回");
      return ;
   }
   new_strategy_recude_new((NewStrategy*)self);
}

/**
 * 当finish_decl后调用
 * Abc abc=new$ Abc();
 */
nboolean new_stack_init_object(NewStack *self,tree var)
{
   return initObject(self,var);
}

/**
 * Abc abc;
 * abc=new$ Abc();
 */
nboolean new_stack_modify_object(NewStack *self,tree var)
{
   return initObject(self,var);
}

static char * getRemainToken(NewStack *self)
{
   NString *codes=n_string_new("");
   c_parser *parser=((NewStrategy *)self)->parser->parser;
   int tokenCount=parser->tokens_avail;
   int i;
   for(i=0;i<tokenCount;i++){
      c_token *token;
      if(i==0){
         token=c_parser_peek_token (parser);
      }else if(i==1){
         token=c_parser_peek_2nd_token (parser);
      }else{
         token=c_parser_peek_nth_token (parser,i);
      }
      char *re=aet_utils_convert_token_to_string(token);
      if(re==NULL){
         n_error("token不能转成字符!!!");
         return NULL;
      }
      n_string_append(codes,re);
   }
   for(i=0;i<tokenCount;i++){
      c_parser_consume_token (parser);
   }
   char *result=NULL;
   if(codes->len>0)
      result=n_string_free(codes,FALSE);
   else
      n_string_free(codes,TRUE);
   return result;
}

#define NO_NAME_VAR_NAME "catObject"

void new_stack_create_object_no_name(NewStack *self,ClassName *className,GenericModel *genericDefine,
      char *ctorStr,tree mtcsPlatType)
{
   char *tempVarName=class_util_create_new_object_temp_var_name(className->sysName,CREATE_OBJECT_METHOD_STACK);
   ClassInit *classInit=((NewStrategy *)self)->classInit;
   NString *codes=n_string_new("");
   n_string_append(codes,"({\n");
   char *varName=NO_NAME_VAR_NAME;
   n_string_append_printf(codes,"\t %s %s;\n",className->sysName,varName);
   //完成如 return new Abc();返回的是值而不是指针。
   new_strategy_new_object_from_stack_no_name((NewStrategy *)self,varName,
         genericDefine,ctorStr,className,codes,mtcsPlatType);
   //指示加入cleanup
   n_string_append_printf(codes,"%s %d %s\n",RID_AET_GOTO_STR,GOTO_ADD_CLEANUP,varName);
   n_string_append_printf(codes,"\t%s;\n",varName);
   n_string_append(codes,"})");

   char *remain= getRemainToken(self);
   if(remain!=NULL){
      n_string_append_printf(codes,"%s\n",remain);
      n_free(remain);
   }
   new_strategy_add_new((NewStrategy*)self,className,varName);
   new_strategy_set_var_type((NewStrategy*)self,NEW_OBJECT_LOCAL);
   aet_utils_add_token_free(parse_in,codes->str,codes->len);
   n_debug("new_stack_create_object_no_name 源代码:\n%s\n",codes->str);
   n_string_free(codes,FALSE);
   free(tempVarName);
}

/**
 * 加入清理函数:
 * 代码像这样：
   TFirst getvalue(){
      return new$ TFirst();
   }
 */
void new_statck_add_cleanup(NewStack *self,const char *varName)
{
   tree varDecl = lookup_name(get_identifier(varName));
   gcc_assert(varDecl);
   addCleanup(self,input_location,varDecl);
}


NewStack *new_stack_new()
{
   NewStack *self = n_slice_alloc0 (sizeof(NewStack));
   newStackInit(self);
   return self;
}

