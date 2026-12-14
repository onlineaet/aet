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
#include "opts.h"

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
#include "supercall.h"
#include "aetinfo.h"
#include "c-aet.h"
#include "aetprinttree.h"
#include "classfunc.h"
#include "funcmgr.h"
#include "classinfo.h"
#include "aetprinttoken.h"
#include "classimpl.h"
#include "mtcsparser.h"
#include "makefileparm.h"
#include "aetlib.h"

#define SEPARATION  "#$%"


static void superCallInit(SuperCall *self)
{
   self->fieldsTable=n_hash_table_new(n_str_hash,n_str_equal);
   self->recordErrorTable=n_hash_table_new(n_str_hash,n_str_equal);
   self->parentDeviceDeclArray=n_ptr_array_new();
   self->allFuncTable =NULL;
}

/////////////////以下是对super$的解析----------------------/
/**
 * 把 super$转成表达式 ((AObject*)self)
 */
static tree superAtPostfixExpression(SuperCall *self,ClassName *className,location_t  loc)
{
   c_parser *parser=self->parser->parser;
   ClassInfo *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   if(info==NULL){
      c_parser_error (parser, "找不到类。");
      return error_mark_node;
   }
   char *sysName=info->parentName.sysName;
   if(sysName==NULL){
      c_parser_error (parser, "找不到父类！");
      return error_mark_node;
   }
   ClassInfo *parentInfo=class_mgr_get_class_info_by_class_name(class_mgr_get(),&info->parentName);
   if(parentInfo==NULL){
      c_parser_error (parser, "找不到父类。");
      return error_mark_node;
   }
   tree parmOrVar=lookup_name(aet_utils_create_ident("self"));
   tree recordId=aet_utils_create_ident(sysName);
   tree record=lookup_name(recordId);
   if(!record || record==NULL_TREE || record==error_mark_node){
      error("没有找到 class %qs",sysName);
   }
   tree recordType=TREE_TYPE(record);
   tree type=build_pointer_type(recordType);
   tree castParent = build1 (NOP_EXPR, type, parmOrVar);
   protected_set_expr_location (castParent, loc);
   AET_LANG_FLAG_5(castParent)=1;//重要 表示这是super$->调用。class_ref_build_deref 会用到。
   return castParent;
}

/**
 * 解析super$
 * 两种形式
 * 1.super$->func()
 * 2.int value = super->func (属于 postfix形式)
 * super_call_parser_at_postfix_expression 解析第二种。用的是生成tree的方法
 * 第一种情况，会进入 c_parser_statement_after_labels 然后调用 class_impl_parser_super 处理构造函数中调用super$(),
 * 调用父函数留到c_parser_expression-->c_parser_expr_no_commas-->c_parser_postfix_expression
 * 与第二种情况相同了
 */
tree  super_call_parser_at_postfix_expression(SuperCall *self,ClassName *className)
{
   c_parser *parser=self->parser->parser;
   if(!self->parser->isAet){
      c_parser_error (parser, "super关键字只能用在类的实现中。");
      return error_mark_node;
   }
   location_t  loc = c_parser_peek_token (parser)->location;
   c_parser_consume_token (parser);//consume super$
   if (c_parser_next_token_is (parser, CPP_DEREF)){
      tree result=superAtPostfixExpression(self,className,loc);
      return result;
   }else if(c_parser_next_token_is (parser, CPP_OPEN_PAREN)){
      //如果出现super(但不是第一条句时错的
      c_parser_error (parser, "类函数中不能有super$()语句。");
   }else{
      c_parser_error (parser, "super后只能是->或(符号。");
   }
   return error_mark_node;
}

/**
 * 函数表中存的是地址，作为函数所在地址，调用时要有函数声明。
 */
static tree createTypeDecl(ClassName *atSysName,ClassFunc*primitive)
{
   char fname[255];
   sprintf(fname,"_%s_%s",atSysName->sysName,primitive->rawMangleName);
   tree decl = lookup_name(get_identifier(fname));
   if(decl)
      return decl;
   tree fntype=TREE_TYPE(primitive->fieldDecl);
   fntype=TREE_TYPE(fntype);
   tree pointer=build_pointer_type(fntype);
   tree typeNameId=aet_utils_create_ident(fname);
   decl = build_decl (input_location, TYPE_DECL, typeNameId, pointer);
   DECL_ARTIFICIAL (decl) = 1;
   DECL_CONTEXT(decl)=NULL_TREE;
   DECL_EXTERNAL(decl)=0;
   TREE_STATIC(decl)=0;
   TREE_PUBLIC(decl)=0;
   set_underlying_type (decl);
   record_locally_defined_typedef (decl);
   c_c_decl_bind_file_scope(decl);//放在file_scope，c_c_decl_bind_file_scope是增加的,原本没有
   finish_decl (decl, input_location, NULL_TREE,NULL_TREE, NULL_TREE);
   return decl;
}

/**
 * 替换第一个参数的类型到sysName;
 */
static tree  replaceSelfType(tree fieldDecl,char *sysName)
{
   tree fieldType=TREE_TYPE(fieldDecl);
   tree fieldFunType=TREE_TYPE(fieldType);
   tree fieldReturnType=TREE_TYPE(fieldFunType);
   int count=0;
   tree paramTypes[30];
   for (tree al = TYPE_ARG_TYPES (fieldFunType); al; al = TREE_CHAIN (al)){
      tree type=TREE_VALUE(al);
      paramTypes[count++]=type;
   }

   //这里 classInfo的 record recordTypeDecl还是空的。
   tree typedecl=lookup_name(get_identifier(sysName));
   tree classRecord=TREE_TYPE(typedecl);
   paramTypes[0]=build_pointer_type(classRecord);
   tree param_type_list = NULL;
   int i;
   for(i=0;i<count;i++)
      param_type_list = tree_cons (NULL_TREE, paramTypes[i], param_type_list);
   param_type_list = nreverse (param_type_list);
   tree fntype = build_function_type (fieldReturnType, param_type_list);
   return fntype;
}

static tree createFunctionDecl(location_t loc,ClassFunc *func,char *trueName,char *trueSysName)
{
   char *fname = trueName?trueName:func->mangleFunName;
   tree decl = lookup_name(get_identifier(fname));
   printf("createFunctionDecl --- %s %p\n",fname,decl);
   if(decl)
      return decl;
   tree fntype=TREE_TYPE(func->fieldDecl);
   fntype=TREE_TYPE(fntype);
   if(trueSysName && strcmp(func->className->sysName,trueSysName)){
      fntype = replaceSelfType(func->fieldDecl,trueSysName);
   }

   tree fndecl = build_decl (loc, FUNCTION_DECL, get_identifier(fname), fntype);
   //加入属性__device__
   DECL_ATTRIBUTES (fndecl) = tree_cons (get_identifier (MTCS_DEVICE_STR), NULL, DECL_ATTRIBUTES (fndecl));
   //重要，汇编ptx时 mtcs_ptx_output_call_insn 会生成 外部函数声明 .extern .func xxxx....
   DECL_EXTERNAL (fndecl) = 1;
   TREE_STATIC (fndecl) = 1;
   DECL_ARTIFICIAL (fndecl) = 0;
   TREE_PUBLIC (fndecl) = 0;
   DECL_CONTEXT (fndecl) = NULL_TREE;
   c_c_decl_bind_file_scope(fndecl);//放在file_scope，c_c_decl_bind_file_scope是增加的,原本没有
   finish_decl (fndecl, loc, NULL_TREE,NULL_TREE, NULL_TREE);
   return fndecl;
}

/**
 * 生成函数的typedecl,如:typedef void (*setData)(AObject *self,int value);
 * 然后这样调用
 * (setData) (((AObject *)self)->superCalls[index])
 */
//------------------第三版super设计，数组变成全局的，原来的是定义在类中--------------------------
static void createParentSuperVarName(char *sysName,char *afterfix,char *buffer)
{
   sprintf(buffer,"_%s_parent_%s",sysName,afterfix);
}


SuperCall *super_call_new()
{
   SuperCall *self = n_slice_alloc0 (sizeof(SuperCall));
   superCallInit(self);
   self->parser = aet_parser_get();
   return self;
}

/////////////////----新版-------------------------
/**
 * 从父类获取声明
 */
static ClassFunc *findParent(ClassName *className,ClassFunc *func)
{
   ClassInfo *info = class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   ClassName *parent = &info->parentName;
   if(parent->sysName){
      NPtrArray    *funcParentArray=func_mgr_get_funcs(func_mgr_get(),parent);
      int i;
      for(i=0;i<funcParentArray->len;i++){
         ClassFunc *p=n_ptr_array_index(funcParentArray,i);
         if(p->fieldDecl && strcmp(p->rawMangleName,func->rawMangleName)==0){
            return p;
         }
      }
   }else{
      return NULL;
   }
   return findParent(parent,func);
}

/**
 * 从父类获取声明
 */
static ClassFunc *getFuncFromParent(ClassName *parentClassName,char *rawMangleName)
{
   NPtrArray    *funcArray=func_mgr_get_funcs(func_mgr_get(),parentClassName);
   if(!funcArray || funcArray->len==0)
      return NULL;
   int i;
   for(i=0;i<funcArray->len;i++){
      ClassFunc *f = n_ptr_array_index(funcArray,i);
      if(f->fieldDecl && strcmp(f->rawMangleName,rawMangleName)==0)
         return f;
   }
   return NULL;
}


static struct c_expr createConvertExpr(SuperCall *self,location_t loc,
      tree typeDecl,int x,char *varName)
{
   tree varDecl = lookup_name(get_identifier(varName));
   tree element=build_int_cst(integer_type_node,x);
   tree arrayRef = build4 (ARRAY_REF, long_unsigned_type_node, varDecl,element, NULL_TREE,NULL_TREE);
   tree ret = build1 (CONVERT_EXPR, TREE_TYPE(typeDecl), arrayRef);
   struct c_expr expr;
   expr.value=ret;
   return expr;
}


static void addClass(SuperCall *self,char *sysName)
{
   int i;
   int count = self->recordData.count;
   for(i=0;i<count;i++){
      if(strcmp(sysName,self->recordData.sysName[i])==0)
         return;
   }
   self->recordData.sysName[count]=sysName;
   self->recordData.count++;
}

///--------------构造函数表------------------
static char *createFuncTable(char *fileName)
{
   FILE *fp=fopen(fileName,"r");
   if(!fp){
      n_error("函数表不存在:%s\n",fileName);
   }
   char *buffer =xmalloc(1024*100);
   int rev = fread(buffer,1,1024*100,fp);
   if(rev<=0)
      n_error("函数表无内容:%s\n",fileName);
   fclose(fp);
   buffer[rev]='\0';
   char *functable = strstr(buffer,SEPARATION);
   if(!functable)
      n_error("函数表无内容:%s\n",fileName);
   functable+=strlen(SEPARATION);
   return functable;
}

static inline int getsub(char *abc)
{
   int i=0;
   while(!(abc[i]==',' || abc[i]=='\n' || abc[i]=='\0')){
      i++;
   }
   return i;
}

static int getFuncTableIndex(char *functable,char *sysName,char *rawMangleFuncName,char **trueName)
{
   char f[256];
   sprintf(f,"%s:",sysName);
   char *ret = strstr(functable,f);
   if(!ret){
      printf("找不到类名:%s\n",sysName);
      return -1;
   }
   ret+=strlen(f);
   char *line=strstr(ret,"\n");
   if(!line){
      printf("到字符串尾部:%s\n",ret);
      line = ret+strlen(ret);
   }
   int index = 0;
   while(1){
      char *re = strstr(ret,",");
      if(!re){
         if(!strncmp(ret,rawMangleFuncName,strlen(rawMangleFuncName))){
            char *p=ret+strlen(rawMangleFuncName)+1;//跳过"-"号
            int len = getsub(p);
            *trueName = xstrndup(p,len);
            return index;
         }
         return -1;
      }

      if(!strncmp(ret,rawMangleFuncName,strlen(rawMangleFuncName))){
         char *p=ret+strlen(rawMangleFuncName)+1;//跳过"-"号
         int len = getsub(p);
         *trueName = xstrndup(p,len);
         return index;
      }
      if(re>line)
         return -1;
      re+=1;//跳过逗号,
      index++;
      ret = re;
   }
   return -1;
}

/**
 * c_parser_postfix_expression_after_primary
 *   -->class_impl_replace_func_id
 *     -->super_call_replace_super_call
 *   -->class_impl_record_mtcs_call
 *     -->mtcs_lanuch_replace_call
 *        -->mtcs_lanuch_replace_call
 */
tree super_call_replace_super_call(SuperCall *self,location_t expr_loc,vec<tree, va_gc> *exprlist,ClassFunc *func)
{
   if(!self->parser->isAet)
      return NULL_TREE;
   ClassName  *currentClassName=class_impl_get()->className;
   ClassInfo  *classInfo=class_mgr_get_class_info_by_class_name(class_mgr_get(),currentClassName);
   ClassName  *parentClassName = &classInfo->parentName;
   ClassInfo  *parentInfo = class_mgr_get_class_info_by_class_name(class_mgr_get(),parentClassName);

   //需要调用到父类的方法 rawMangleName与 func的 rawMangleName相同
   nboolean needSecondCompile = TRUE;
   ClassFunc *parentFunc = getFuncFromParent(parentClassName,func->rawMangleName);
   ClassFunc *toFunc = parentFunc;

   if(parentFunc){
      //检查是不是私有的或抽象方法
      if(class_func_is_private(parentFunc)){
         error_at(expr_loc,"不能访问父类的私有方法。");
         return NULL_TREE;
      }
      if(class_func_is_abstract(parentFunc)){
         error_at(expr_loc,"不能用super$访问父类的抽象方法。");
         return NULL_TREE;
      }
      if(!class_func_have_super(parentFunc)){
         error_at(expr_loc,"不支持super$调用。");
         return NULL_TREE;
      }

      //在父类查到函数声明不是私有的也不是抽象方法，肯定在父类中有实现
      needSecondCompile = FALSE;
   }else{
      //在父类找不到声明，更不可能找到定义。
      //一直找到AObject,检查是否存在声明，如果没有报错
      ClassFunc *parentParentFunc = findParent(parentClassName,func);
      if(parentParentFunc==NULL){
         error_at(expr_loc,"方法%qs在父类不存在",func->orgiName);
         return NULL_TREE;
      }else{
         if(class_func_is_private(parentParentFunc)){
            error_at(expr_loc,"不能访问父类的私有方法。");
            return NULL_TREE;
         }

         if(!class_func_have_super(parentParentFunc)){
            error_at(expr_loc,"不支持super$调用。");
            return NULL_TREE;
         }

         //如果该方法在父类的父类是抽象方法，当前父类一级继承它，并且不是抽象类，父类一定实现了该方法
         if(strcmp(parentInfo->parentName.sysName,parentParentFunc->className->sysName)==0
               && !class_info_is_abstract_class(parentInfo)){
           // needSecondCompile = FALSE;
         }
         toFunc = parentParentFunc;
      }
   }

   ClassInit *classInit =class_impl_get()->classInit;
   int x = 0;
   char varName[256];
   class_init_create_func_table_name(varName,parentClassName->sysName);
   struct c_expr expr;
   tree typeDecl=createTypeDecl(toFunc->className,toFunc);
   char *trueName = NULL;
   char *trueSysName = NULL;
   if(!needSecondCompile){
     //方法在父类的函数表的索引
      x = class_init_get_func_table_index(classInit, parentClassName,func->rawMangleName);
      gcc_assert(x>=0);
   }else{
      if(makefile_parm_is_second_compile(makefile_parm_get())){
         //在这里我们已经有了全部类的函数表，可以找到函数地址下标了。
         printf("第二次编译supercall functable:%s\n",makefile_parm_get()->functableFile);
         if(!self->allFuncTable){
            self->allFuncTable = createFuncTable(makefile_parm_get()->functableFile);
         }
         ClassName *start=  parentClassName;
         x = -1;
         while(start){
            x = getFuncTableIndex(self->allFuncTable,start->sysName,func->rawMangleName,&trueName);
            if(x>=0){
               class_init_create_func_table_name(varName,start->sysName);
               trueSysName = start->sysName;
               break;
            }
            ClassInfo *info = class_mgr_get_class_info_by_class_name(class_mgr_get(),start);
            if(class_info_is_root(info))
               break;
            start = &info->parentName;
         }
         if(x==-1){
            n_error("函数表中没有函数：%s\n",func->orgiName);
            return NULL_TREE;
         }
         needSecondCompile = FALSE;
      }
   }
   if(!class_func_is_mtcs(toFunc) || class_func_is_kernel(toFunc)){
      //printf("创建主机或kernel super调用 %d %s %s\n",x,varName,toFunc->mangleFunName);
      expr=createConvertExpr(self,expr_loc,typeDecl,x,varName);
   }else if(class_func_is_device(toFunc)){
      if(class_func_is_host(toFunc)){
         //如果是host device函数，创建两个parent变量，因为从host device函数分裂的设备函数是setData_device对用户不可见的，
         expr=createConvertExpr(self,expr_loc,typeDecl,x,varName);
      }else{
         //直接调用函数 trueName
         //printf("needSecondCompile -- %d %s %s\n",needSecondCompile,trueName,toFunc->mangleFunName);
         expr.value = createFunctionDecl(expr_loc,toFunc,trueName,trueSysName);
         tree fntype=TREE_TYPE(expr.value);
         tree selftype = TYPE_ARG_TYPES (fntype);
         selftype=TREE_VALUE(selftype);
         tree firstParm = (*exprlist)[0];
         if(TREE_TYPE(firstParm)!=selftype){
            n_debug("supercall.c 设备函数替换第一个参数据 %d %s %s\n",needSecondCompile,trueName,toFunc->mangleFunName);
            firstParm = build1 (NOP_EXPR, selftype, firstParm);
            exprlist->ordered_remove(0);
            vec_safe_insert (exprlist, 0, firstParm);
         }

      }
   }

   if(needSecondCompile){
      //变成一个implicitly处理
      //记录二次编译的信息
      //收集父类信息
      while(parentInfo->className.sysName){
         if(!strcmp(parentInfo->className.userName,AET_ROOT_OBJECT)){
            break;
         }
         addClass(self,parentInfo->className.sysName);
         parentInfo = class_mgr_get_class_info_by_class_name(class_mgr_get(),&parentInfo->parentName);
      }
      n_debug("supercall.c 没有找到匹配的父类函数指针，需要第二次编译:%s count:%d\n",func->orgiName,self->recordData.count);
   }

   if(aet_utils_valid_tree(expr.value)){
      return expr.value;
   }
   return NULL_TREE;
}

#define SUPER_CALL_START "SUPER_CALL START:"
#define SUPER_CALL_END   "SUPER_CALL END:"

/**
 * 编译完文件后，middlefile.c调用
 */
char  *super_call_get_save(SuperCall *self)
{
   int count = self->recordData.count;
   if(count==0)
      return NULL;
   NString *codes=n_string_new("");
   n_string_append(codes,SUPER_CALL_START"\n");

   int i;
   for(i=0;i<count;i++){
      n_string_append(codes,self->recordData.sysName[i]);
      if(i==count-1)
         n_string_append(codes,"\n");
      else
         n_string_append(codes,FILE_SPERATOR_STRING);
   }
   n_string_append(codes,in_fnames[0]);
   n_string_append(codes,"\n");
   n_string_append(codes,makefile_parm_get_object_file(makefile_parm_get()));
   n_string_append(codes,"\n");
   n_string_append(codes,SUPER_CALL_END"\n");
   return n_string_free(codes,FALSE);
}

/**
 * 正在编译 temp_func_track_45.c时调用
 */
NPtrArray * super_call_create_array(char *buffer)
{
   if(buffer==NULL)
      return NULL;
   NPtrArray *array=n_ptr_array_new();
   char *c=buffer;
   while(strstr(c,SUPER_CALL_START)){
      char *start=strstr(c,SUPER_CALL_START);
      //printf("r0 is :%s\n",start);
      char *n=start+strlen(SUPER_CALL_START)+1;//加1跳过 LINK_START 后的\n号
    //  printf("r1 is :%s\n",n);
      char *end=strstr(n,SUPER_CALL_END);
      //printf("r2 is :%s\n",end);
      int len=strlen(n);
      int remain=strlen(end);
      char *ret=xmalloc(len-remain+1);
      memcpy(ret,n,len-remain);
      ret[len-remain]='\0';
      //printf("mtcslink.c createLinkInfoArray :%s\n",ret);
      n_ptr_array_add(array,ret);
      c = end+strlen(SUPER_CALL_END);
   }
   return array;
}

static void addSysName(NPtrArray *arrays,const char *sysName)
{
   int i;
   for(i=0;i<arrays->len;i++){
      char *item = n_ptr_array_index(arrays,i);
      if(strcmp(item,sysName)==0)
         return;
   }
   n_ptr_array_add(arrays,n_strdup(sysName));
}

/**
 * 所有aet的.o文件中的section aetprog的内容转在AetProgData
 * 并保存到 NPtrArray
 * aetprogs是多个文件中的aetprog组成的字符串，格式如下：
 * cfile1,ofile1,1,A,B\n
 * cfile2,ofile1,0,TFirst,TSecond\n
 * ...
 * free_aet_prog 来自aetmicro.h中的定义
 * create_aet_prog后 classAtFile[i]会变，因为调用了strtok_r
 */
static NPtrArray * createAetProgData(char *aetprogs)
{
   NPtrArray *arrays=n_ptr_array_new_with_free_func(free_aet_prog);
   char **classAtFile = n_strsplit(aetprogs,"\n",-1);
   int len = n_strv_length(classAtFile);
   int i,j;
   for(i=0;i<len;i++){
      if(classAtFile[i] && strlen(classAtFile[i])>0){
         AetProgData *data = create_aet_prog(classAtFile[i]);
         n_ptr_array_add(arrays,data);
      }
   }
   n_strfreev(classAtFile);
   return arrays;
}

/*
 * 类所在的ofile
 */
static char *findClassAtOFile(NPtrArray *aetprogArray,const char *sysName)
{
   int len = aetprogArray->len;
   int i,j;
   for(i=0;i<len;i++){
      AetProgData *d=n_ptr_array_index(aetprogArray,i);
      for(j=0;j<d->count;j++){
         if(strcmp(sysName,d->sysName[j])==0)
            return d->ofile;
      }
   }
   return NULL;
}

/**
 * 参数aegprogs是从所有.o文件读取section aetprog取出的。
 * 然后保存在temp_func_track_45.c 中作为源码的一部份，
 * 在编译temp_func_track_45.c时提取出来。
 * 格式是:cfile+","+ofile+","+useMtcs+","+sysName+","+...
 * 具体编码见 middlefile.c中的writeNote
 * 分两段保存
 * 1.第二次编译的调用super的.c+","+.o
 * 2.加分隔符#$%
 * 3.类名+":"+函数名+","+函数名+","+...
 */
void super_call_create_second_compile_file(NPtrArray **arrays,int aLen,int infoPos,
      char *aetprogs,char *objectRootPath)
{
   NPtrArray *allSysName=n_ptr_array_new_with_free_func(free);
   //所有.o文件中包含的类实现
   NPtrArray *aetprogArray = createAetProgData(aetprogs);
   NString *secondCompileFile = n_string_sized_new(512);
   int i,j;
   for(i=0;i<aLen;i++){
      NPtrArray **as=(NPtrArray **)arrays[i];
      NPtrArray *data = as[infoPos];//这是关键 data = super_call_create_array
      gcc_assert(data->len<=1);
      if(data->len==0)
         continue;
      char *str=n_ptr_array_index(data,0);
      //依赖的父类有什么？这些父类所在的.o文件 收集所有的依赖的类名所在的.o文件和需要二次编译的源文件名。
      //str的内容来自super_call_get_save
      char **items=n_strsplit(str,"\n",-1);
      char *sysNames = items[0];
      char *cfile = items[1];
      char *ofile = items[2];
      char **sysNameItems=n_strsplit(sysNames,FILE_SPERATOR_STRING,-1);
      for(j=0;j<n_strv_length(sysNameItems);j++){
         if(sysNameItems[j] && strlen(sysNameItems[j])>0);
            addSysName(allSysName,sysNameItems[j]);
      }
      n_debug("super_call_create_second_compile_file 00 sysName:%s\n cfile:%s\n ofile:%s\n",sysNames,cfile,ofile);
      n_string_append_printf(secondCompileFile,"%s,%s\n",cfile,ofile);
      n_strfreev(sysNameItems);
      n_strfreev(items);
   }
   //已经收集了所有super依赖的类名。查找这些类名所在的.o文件，如果不存在，到库里找
   NString *allFuncTableCodes=n_string_sized_new(512);
   char *needFindFromLib[100];
   int need=0;
   for(i=0;i<allSysName->len;i++){
      char *sysName = n_ptr_array_index(allSysName,i);
      char *ofile = findClassAtOFile(aetprogArray,sysName);
      if(ofile){
         char funcTableVarName[256];
         class_init_create_func_table_name_for_string(funcTableVarName,sysName);
         n_debug("super_call_create_second_compile_file 11 \nsysName:%s\n ofile:%s\n varName:%s\n",
                  sysName,ofile,funcTableVarName);
        //读取.o的内容
        char *ret = aet_lib_get_func_table(ofile,funcTableVarName);
        n_string_append_printf(allFuncTableCodes,"%s:%s\n",sysName,ret);
        free(ret);
      }else{
         //从库中查找
         needFindFromLib[need++]=sysName;
      }
   }

   if(need>0){
      char *files[100];
      int isSoFile[100];
      int libFileCount =   aet_lib_get_aet_lib(files,isSoFile);
      if(libFileCount==0){
         n_error("没有库被用来查找类函数表。%s...",needFindFromLib[0]);
      }
      //如何查找呢
      for(i=0;i<need;i++){
         char funcTableVarName[256];
         class_init_create_func_table_name_for_string(funcTableVarName,needFindFromLib[i]);
         nboolean find = FALSE;
         for(j=0;j<libFileCount;j++){
            char *ret = aet_lib_get_func_table(files[j],funcTableVarName);
            if(ret){
               n_debug("在库文件中找函数表字符串如下: %s %s\n",files[j],ret);
               n_string_append_printf(allFuncTableCodes,"%s:%s\n",needFindFromLib[i],ret);
               free(ret);
               find = TRUE;
               break;
            }
         }
         if(!find){
            n_error("库中找不到类%s的函数表",needFindFromLib[i]);
         }
      }
      for(i=0;i<need;i++){
         free(files[i]);
      }
   }
  // printf("匹配super$调用的所有函数表如下:%s\n",allFuncTableCodes->str);
   n_ptr_array_unref(aetprogArray);
   n_ptr_array_unref(allSysName);
   char saveFile[512];
   //这是与aetcollect的协议 在ifaceimpl.c中也有类似
   sprintf(saveFile,"%s/%s",objectRootPath,AET_SUPER_CALL_FILE_LIST);
   if(secondCompileFile->len>0 && allFuncTableCodes->len>0){
      //写入需要编译的二次文件中
      FILE *fp=fopen(saveFile,"w");
      fwrite(secondCompileFile->str,1,secondCompileFile->len,fp);
      fwrite(SEPARATION,1,strlen(SEPARATION),fp);
      fwrite(allFuncTableCodes->str,1,allFuncTableCodes->len,fp);
      fclose(fp);
   }else if(secondCompileFile->len==0 && allFuncTableCodes->len==0){
      //移走需要编译的二次文件
      remove(saveFile);
   }else{
      n_error("类函数表没找到");
   }
   n_string_free(secondCompileFile,TRUE);
   n_string_free(allFuncTableCodes,TRUE);
}

static int file_exists (const char *name)
{
  return access (name, R_OK) == 0;
}

int super_call_get_seond_compile_file (char *objectRootPath,char **ret)
{
   char fileName[256];
   //这是与aetcollect的协议 在ifaceimpl.c中也有类似
   sprintf(fileName,"%s/%s",objectRootPath,AET_SUPER_CALL_FILE_LIST);
   if(!file_exists(fileName)){
      //printf("compileGeneric 第二次编译的文件不存在 %s\n",fileName);
      return 0;
   }
   FILE *fp=fopen(fileName,"r");
   char buffer[1024*100];
   int rev = fread(buffer,1,1024*100,fp);
   fclose(fp);
   if(rev<=0)
      return 0;
   buffer[rev] = '\0';

   int len=strlen(buffer)-strlen(strstr(buffer,SEPARATION));
   char *files=xstrndup(buffer,len);
   char **items=n_strsplit(files,"\n",-1);
   len = n_strv_length(items);
   int i;
   int count = 0;
   for(i=0;i<len;i++){
      if(items[i] && strlen(items[i])>0){
         char *b=strstr(items[i],",");
         int slen=strlen(items[i])-strlen(strstr(buffer,","));
         char *nn=xstrndup(items[i],slen);
         ret[count++]=nn;
      }
   }
   n_strfreev(items);
   free(files);
   return count;
}

void super_call_rewrite_second_compile_file (char *objectRootPath,char **newFiles,int count)
{
   char fileName[256];
   sprintf(fileName,"%s/%s",objectRootPath,AET_SUPER_CALL_FILE_LIST);
   FILE *fp=fopen(fileName,"r");
   if(!fp){
      n_error("打不开文件:%s\n",fileName);
      return;
   }

   char buffer[1024*100];
   int rev = fread(buffer,1,1024*100,fp);
   fclose(fp);
   if(rev<=0)
      return;
   buffer[rev] = '\0';

   char *functable = strstr(buffer,SEPARATION);
   fp=fopen(fileName,"w");
   int i;
   for(i=0;i<count;i++){
      fwrite(newFiles[i],1,strlen(newFiles[i]),fp);
      fwrite("\n",1,1,fp);
   }
   fwrite(functable,1,strlen(functable),fp);
   fclose(fp);
}



