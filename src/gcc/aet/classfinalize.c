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
#include "toplev.h"

#include "stor-layout.h"
#include "varasm.h"
#include "trans-mem.h"
#include "c-family/c-pragma.h"
#include "gcc-rich-location.h"
#include "c-family/c-common.h"
#include "gimple-expr.h"

#include "c/c-tree.h"

#include "c-family/name-hint.h"
#include "c-family/known-headers.h"
#include "c-family/c-spellcheck.h"
#include "c-aet.h"
#include "../libcpp/internal.h"
#include "c/c-parser.h"
#include "c/gimple-parser.h"

#include "../libcpp/include/cpplib.h"
#include "aet-c-parser-header.h"

#include "aetutils.h"
#include "classmgr.h"
#include "classfinalize.h"
#include "classimpl.h"
#include "aetinfo.h"
#include "c-aet.h"
#include "classfinalize.h"
#include "aetprinttree.h"
#include "aetprinttoken.h"
#include "classfunc.h"
#include "funcmgr.h"
#include "genericimpl.h"

static void classFinalizeFinalize(ClassFinalize *self)
{
}


static struct c_arg_info *createParam (c_parser *parser, char *className)
{
   struct c_declspecs *specs;
   push_scope ();
   specs = build_null_declspecs ();
   struct c_typespec t;
   t.kind = ctsk_typedef;
   tree value=aet_utils_create_ident(className);
   t.spec = lookup_name (value);
   t.expr = NULL_TREE;
   t.expr_const_operands = true;
   c_token *token = c_parser_peek_token (parser);//随便找一个位置
   declspecs_add_type (token->location, specs, t);
   finish_declspecs (specs);
   specs->attrs = NULL_TREE;
   location_t start_loc = c_parser_peek_token (parser)->location;

   struct c_declspecs *quals_attrs = build_null_declspecs ();
   value=aet_utils_create_ident("self");
   struct c_declarator *paramDeclarator= build_id_declarator (value);
   paramDeclarator->id_loc = c_parser_peek_token (parser)->location;
   struct c_declarator *pointer= make_pointer_declarator (quals_attrs, paramDeclarator);

   c_declarator *id_declarator = pointer;
   while (id_declarator && id_declarator->kind != cdk_id){
      id_declarator = id_declarator->declarator;
   }
   location_t end_loc = parser->last_token_location;
   location_t caret_loc = (id_declarator->u.id.id ? id_declarator->id_loc : start_loc);
   location_t param_loc = make_location (caret_loc, start_loc, end_loc);
   tree expr;
   struct c_parm *parm= build_c_parm (specs, NULL_TREE,pointer, param_loc);
   GenericModel *genericsModel=generic_impl_pop_generic_from_declspecs(generic_impl_get(),parm->specs);
   //zclei 该方法原来没有返回什，为了支持泛型现在加上
   tree decl=class_impl_push_parm_decl/*!push_parm_decl*/(class_impl_get(),parm, &expr);
   if(genericsModel!=NULL){
      c_aet_set_generics_model(decl,genericsModel);
   }else{
      c_aet_set_generics_model(decl,NULL);//zclei 必设为空，decl可能重用
   }
   struct c_arg_info * args= get_parm_info (false, expr);
   pop_scope ();
   return args;
}

static nboolean  haveFieldOrDefine(ClassFinalize *self,ClassName *className,nboolean field)
{
   ClassFunc *func = func_mgr_get_finalize(func_mgr_get(),className);
   if(!func)
      return FALSE;
   char temp[255];
   aet_utils_create_finalize_name(className->userName,temp);
   gcc_assert(strcmp(temp,func->orgiName)==0);
   return aet_utils_valid_tree(field?func->fieldDecl:func->fromImplDefine);
}

/**
 * 手动创建析构函数，需要判断要不要加入 __device__ __host__
 * 加入的依据是，如果有__device__构造函数，就加入。
 */
static ClassFunc *createUnrefOrFinalizeDecl(ClassFinalize *self,ClassName *className,tree structType,char *funcName)
{
   ClassInfo *classInfo = class_mgr_get_class_info(class_mgr_get(),className->sysName);
   location_t loc = classInfo->declLoc;
   c_parser *parser=self->parser->parser;
   struct c_declspecs *specs;
   specs = build_null_declspecs ();
   tree value=aet_utils_create_ident("void");
   struct c_typespec t;
   t.kind = ctsk_resword;
   t.spec = value;
   t.expr = NULL_TREE;
   t.expr_const_operands = true;
   declspecs_add_type (loc, specs, t);
   finish_declspecs (specs);
   tree prefix_attrs = specs->attrs;
   tree all_prefix_attrs = prefix_attrs;
   specs->attrs = NULL_TREE;
   struct c_declspecs *quals_attrs = build_null_declspecs ();
   value=aet_utils_create_ident(funcName);
   struct c_declarator *funcsDeclarator= build_id_declarator (value);
   funcsDeclarator->id_loc = loc;
   struct c_declarator *pointer=make_pointer_declarator (quals_attrs, funcsDeclarator);
   struct c_arg_info *args=createParam(parser,className->sysName);
   struct c_declarator *fundecl = build_function_declarator (args, pointer);
   struct c_declarator *pointerLast=fundecl;//make_pointer_declarator (quals_attrs, fundecl);
   int errInfo=0;
   ClassFunc *newFunc=func_mgr_change_class_func_decl(func_mgr_get(),pointerLast,className,structType,&errInfo);
   tree decls = NULL_TREE;
   tree postfix_attrs = NULL_TREE;
   tree d = grokfield (c_parser_peek_token (parser)->location,pointerLast, specs, NULL_TREE, &all_prefix_attrs,NULL);
   decl_attributes (&d, chainon (postfix_attrs,all_prefix_attrs), 0);
   TREE_USED(d) = 1;
   DECL_CHAIN (d) = decls;
   decls = d;
   if(newFunc && errInfo==0){
      class_func_set_premession(newFunc,CLASS_PERMISSION_PUBLIC);
      class_func_set_decl(newFunc,d,STRUCT_DECL);
   }
   return newFunc;
}

nboolean  class_finalize_have_field(ClassFinalize *self,ClassName *className)
{
	return haveFieldOrDefine(self,className,TRUE);
}

nboolean   class_finalize_have_define(ClassFinalize *self,ClassName *className)
{
	return haveFieldOrDefine(self,className,FALSE);
}

/**
 * 创建析构函数声明
 * 如果有主机有设备构造函数析构函数被 __host__ __device__ 修饰。
 * 如果类中有设备构造函数 __device__ 修饰。
 */
tree class_finalize_create_finalize_decl(ClassFinalize *self,ClassName *className,tree structType)
{
   char funcName[255];
   aet_utils_create_finalize_name(className->userName,funcName);
	ClassFunc *newFunc =  createUnrefOrFinalizeDecl(self,className,structType,funcName);
	tree decl = newFunc->fieldDecl;
   //如果有设备构造函数，把析构函数改为 __device__ __host__类型
   if(func_mgr_have_device_constructor(func_mgr_get(),className)){
      //printf("设析构函数的mtcs类型 :%s newFunc:%p funcName:%s\n",className->sysName,newFunc,funcName);
      class_func_set_mtcs(newFunc,TRUE);
      class_func_set_mtcs_type(newFunc,MTCS_FUNC_DEVICE);
      DECL_ATTRIBUTES (decl) = tree_cons (get_identifier (MTCS_DEVICE_STR),NULL_TREE, DECL_ATTRIBUTES (decl));
      if(func_mgr_have_host_constructor(func_mgr_get(),className)){
         class_func_set_mtcs_type(newFunc,MTCS_FUNC_DEVICE_HOST);
         DECL_ATTRIBUTES (decl) = tree_cons (get_identifier (MTCS_HOST_STR),NULL_TREE, DECL_ATTRIBUTES (decl));
      }
   }
   return decl;
}

tree class_finalize_create_unref_decl(ClassFinalize *self,ClassName *className,tree structType)
{
   char funcName[255];
   aet_utils_create_unref_name(className->userName,funcName);
   ClassFunc *newFunc =  createUnrefOrFinalizeDecl(self,className,structType,funcName);
   tree decl = newFunc->fieldDecl;
   return decl;
}

tree class_finalize_create_unref_decl_for_device(ClassFinalize *self,ClassName *className,tree structType)
{
   char funcName[255];
   aet_utils_create_unref_name_for_device(className->userName,funcName);
   ClassFunc *newFunc =  createUnrefOrFinalizeDecl(self,className,structType,funcName);
   tree decl = newFunc->fieldDecl;
   class_func_set_mtcs(newFunc,TRUE);
   class_func_set_mtcs_type(newFunc,MTCS_FUNC_DEVICE);
   class_func_set_premession(newFunc,CLASS_PERMISSION_PUBLIC);
   DECL_ATTRIBUTES (decl) = tree_cons (get_identifier (MTCS_DEVICE_STR),NULL_TREE, DECL_ATTRIBUTES (decl));
   return decl;
}

/**
 * 生成主机类的unref代码，如果析构函数是设备类型，报错。
 */
void class_finalize_build_unref_define(ClassFinalize *self,location_t loc,ClassName *className,NString *codes)
{
   char funcName[255];
   aet_utils_create_unref_name(className->userName,funcName);
   n_string_append_printf(codes,"void %s()\n",funcName);
   n_string_append(codes,"{\n");
  // n_string_append_printf(codes,"fprintf(stderr,\"unref--- %s\\n\");\n",className->sysName);
   ClassInfo *infos[10];
   //获取从本类到AObject的类数组
   int count = class_mgr_get_class_info_desc(class_mgr_get(),className,infos);
   int i;
   for(i=0;i<count;i++){
      char funcName[255];
      aet_utils_create_finalize_name(infos[i]->className.userName,funcName);
      ClassFunc *cf = func_mgr_get_finalize(func_mgr_get(),&infos[i]->className);
      if(class_func_is_mtcs(cf) && !class_func_is_host(cf)){
        // error_at(DECL_SOURCE_LOCATION(cf->fieldDecl),"析构函数不是主机类型的。");
         n_warning("析构函数不是主机类型的。%s\n",infos[i]->className.userName);
         continue;
      }
      n_string_append_printf(codes,"\t((%s *)self)->%s();\n",infos[i]->className.sysName,funcName);
   }
   n_string_append(codes,"}\n");
}

/**
 * 创建类中的unref函数
 */
void class_finalize_build_unref_define_for_device(ClassFinalize *self,location_t loc,
      ClassName *className,NString *codes)
{
   if(func_mgr_have_device_constructor(func_mgr_get(),className)){
      char funcName[255];
      aet_utils_create_unref_name_for_device(className->userName,funcName);
      n_string_append_printf(codes,"__device__ void %s()\n",funcName);
      n_string_append(codes,"{\n");
      //n_string_append_printf(codes,"printf(\"unref---for device %s\\n\");\n",className->sysName);
      ClassInfo *infos[10];
      int count = class_mgr_get_class_info_desc(class_mgr_get(),className,infos);
      int i;
      for(i=0;i<count-1;i++){
         ClassFunc *finalizeFunc = func_mgr_get_finalize(func_mgr_get(),&infos[i]->className);
         if(!class_func_is_device(finalizeFunc)){
            error_at(infos[i]->declLoc,"%qs 没有声明设备类型的析构函数。\n",infos[i]->className.userName);
            continue;
         }
         char funcName[255];
         aet_utils_create_finalize_name(infos[i]->className.userName,funcName);
         n_string_append_printf(codes,"\t((%s *)self)->%s();\n",infos[i]->className.sysName,funcName);
      }
      n_string_append(codes,"\tif(self->objectSize!=0){\n");
      n_string_append_printf(codes,"printf(\"unref---for device 堆内存%s\\n\");\n",className->sysName);
      n_string_append(codes,"\t\tfree((void*)self);\n");
      n_string_append(codes,"\t}\n");
      n_string_append(codes,"}\n");
   }
}

static void createFinalize(ClassFinalize *self,location_t loc,ClassName *className,struct c_declspecs *specs)
{
   c_parser *parser=self->parser->parser;
   //说明在~TFirst之前有属性或其它非类型说明符
   if(specs->typespec_word == cts_int && specs->default_int_p){
      specs->typespec_word = cts_void;
      specs->default_int_p = false;
      specs->type = void_type_node;
   }else if(!specs->declspecs_seen_p){
      struct c_typespec t;
      t.kind = ctsk_resword;
      t.spec = get_identifier("void");
      t.expr = NULL_TREE;
      t.expr_const_operands = true;
      t.has_enum_type_specifier = false;
      declspecs_add_type (loc, specs, t);
   }else{
      error_at(loc,"析构函数不能有返回类型。");
      return ;
   }
   int tokenCount=parser->tokens_avail;
   for(int i=tokenCount;i>0;i--)
      aet_utils_copy_token(&parser->tokens[i-1],&parser->tokens[i-1+1]);
   char finalizeName[255];
   aet_utils_create_finalize_name(className->userName,finalizeName);
   aet_utils_create_token(&parser->tokens[0],CPP_NAME,finalizeName,strlen(finalizeName));
   parser->tokens[0].location = loc;
   parser->tokens_avail=tokenCount+1;
}

nboolean  class_finalize_parser_by_specs(ClassFinalize *self,ClassName *className,struct c_declspecs *specs)
{
   if(className==NULL)
      return FALSE;
   c_parser *parser=self->parser->parser;
   if(class_mgr_is_interface(class_mgr_get(),className)){
      location_t  loc = c_parser_peek_token(parser)->location;
      error_at(loc,"接口不能有析构函数:%qs",className->userName);
      return FALSE;
   }

   if(c_parser_peek_2nd_token(parser)->type==CPP_NAME){
      const char *str1=IDENTIFIER_POINTER (c_parser_peek_2nd_token(parser)->value);
      if(strcmp(str1,className->sysName)){
         error_at(c_parser_peek_2nd_token(parser)->location,
               "析构函数的名称应与类名相同%qs %qs\n",str1,className->userName);
         return FALSE;
      }
      //printf("这里一个释放函数---- %s %s\n",className->userName,className->sysName);
      c_parser_consume_token (parser); //消耗掉 ~
      if(c_parser_peek_2nd_token(parser)->type==CPP_OPEN_PAREN){
         location_t loc = c_parser_peek_token(parser)->location;
         c_parser_consume_token (parser); //消耗掉className
         c_token *who=c_parser_peek_2nd_token (parser);//应该是 void 或)
         if (who->keyword == RID_VOID  || who->type == CPP_CLOSE_PAREN){
            createFinalize(self,loc,className,specs);
            return TRUE;
         }else{
            location_t  loc = c_parser_peek_token(parser)->location;
            error_at(loc,"类%qs的析构函数不能带参数。",className->userName);
            return FALSE;
         }
      //检查有没有参数
      }else{
         location_t  loc = c_parser_peek_token(parser)->location;
         error_at(loc,"这不是类%qs的析构函数。",className->userName);
         return FALSE;
      }
   }
   return FALSE;
}

void  class_finalize_build_finalize_define(ClassFinalize *self,ClassName *className,NString *codes)
{
   char finalizeName[255];
   aet_utils_create_finalize_name(className->userName,finalizeName);
   ClassFunc *func = func_mgr_get_finalize(func_mgr_get(),className);
   gcc_assert(func && strcmp(func->orgiName,finalizeName)==0);
   if(class_func_is_host(func))
      n_string_append(codes," __host__ ");
   if(class_func_is_device(func))
      n_string_append(codes," __device__ ");

   n_string_append(codes,"void ");
   n_string_append(codes,finalizeName);
   n_string_append(codes," ()\n");
   n_string_append(codes,"{\n");
   n_string_append(codes,"}\n");
}

ClassFinalize *class_finalize_new()
{
   ClassFinalize *self = n_slice_alloc0 (sizeof(ClassFinalize));
   classFinalizeFinalize(self);
   self->parser = aet_parser_get();
   return self;
}


