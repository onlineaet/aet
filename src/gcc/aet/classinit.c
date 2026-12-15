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
#include "c/c-tree.h"
#include "../libcpp/internal.h"
#include "c/c-parser.h"
#include "aet-c-parser-header.h"
#include "stringpool.h"

#include "aetutils.h"
#include "classmgr.h"
#include "classinit.h"
#include "aetinfo.h"
#include "c-aet.h"
#include "classinit.h"
#include "aetprinttree.h"
#include "aetprinttoken.h"
#include "classfunc.h"
#include "funcmgr.h"
#include "classbuild.h"
#include "classinterface.h"
#include "classimpl.h"
#include "mtcsparser.h"
#include "classparser.h"

/**
 * 重要的改变：2022-02-26之前
 * 给父类的域方法或父类实现的接口方法赋值都是在newstrategy.c的
 * addMiddleCodes方法调用class_init_override_parent_ref.
 * 但这会丢失在子类中定义的fromImplDefine函数(见ClassFunc.c)
 * 所以给父类赋值改成在子类的实现后的初始化方法中。就不会出现函数“丢失”
 * 的问题。
 */

static char *modifyParentMethod(ClassInit *self,ClassName *childName);
static void optimizeGenericCall(ClassInit *self,ClassName *className,NString *codes);

static void classInitInit(ClassInit *self)
{
   self->fieldsTable=n_hash_table_new(n_str_hash,n_str_equal);
}

/**
 * 给AObject的 free_child 函数指针赋值
 * ((AObject*)self)->free_child=((Abc*)self)->Abc_unref_692658582
 */
char *class_init_modify_root_object_free_child(ClassInit *self,ClassName *className,char *varName)
{
	ClassName *rootClassName=class_mgr_get_class_name_by_user(class_mgr_get(),AET_ROOT_OBJECT);
	char *freeChildMangle=func_mgr_get_mangle_func_name(func_mgr_get(),rootClassName,"free_child");
	gcc_assert(rootClassName && freeChildMangle);
 	char unrefName[255];
 	aet_utils_create_unref_name(className->userName,unrefName);
	char *unrefMangle=func_mgr_get_mangle_func_name(func_mgr_get(),className,unrefName);
	if(unrefMangle==NULL)
		return NULL;
 	return n_strdup_printf("((%s *)%s)->%s=%s->%s;\n",
 	      rootClassName->sysName,varName,freeChildMangle,varName,unrefMangle);
}

/**
 *覆盖AObject的unref方法
 */
char *class_init_coverage_undef_for_device(ClassInit *self,ClassName *className,char *varName)
{
   ClassName *rootClassName=class_mgr_get_class_name_by_user(class_mgr_get(),AET_ROOT_OBJECT);
   char *freeChildMangle=func_mgr_get_mangle_func_name(func_mgr_get(),rootClassName,"unref");
   gcc_assert(rootClassName && freeChildMangle);
   char unrefName[255];
   aet_utils_create_unref_name_for_device(className->userName,unrefName);
   char *unrefMangle=func_mgr_get_mangle_func_name(func_mgr_get(),className,unrefName);
   if(unrefMangle==NULL)
      return NULL;
   return n_strdup_printf("((%s *)%s)->%s=%s->%s;\n",
         rootClassName->sysName,varName,freeChildMangle,varName,unrefMangle);
}

static void fillFreeChildMethodForAObject(ClassName *className,NString *codes)
{
	ClassName *rootClassName=class_mgr_get_class_name_by_user(class_mgr_get(),AET_ROOT_OBJECT);
	char *freeChildMangle=func_mgr_get_mangle_func_name(func_mgr_get(),rootClassName,"free_child");
   gcc_assert(rootClassName && freeChildMangle);
 	char unrefName[255];
 	aet_utils_create_unref_name(className->userName,unrefName);
	char *unrefMangle=func_mgr_get_mangle_func_name(func_mgr_get(),className,unrefName);
	if(unrefMangle==NULL)
		return ;
 	n_string_append_printf(codes,"\t((%s *)self)->%s=%s;\n",rootClassName->sysName,freeChildMangle,unrefMangle);
}

/**
 * 这里比较特殊，在于把一个静态函数赋值给类成员函数
 */
static void fillGetClassMethodForAObject(ClassName *className,char *funcName,NString *codes)
{
	ClassName *rootClassName=class_mgr_get_class_name_by_user(class_mgr_get(),AET_ROOT_OBJECT);
	if(rootClassName==NULL)
		return ;
	char *getClassMangle=func_mgr_get_mangle_func_name(func_mgr_get(),rootClassName,"getClass");
	if(getClassMangle==NULL)
		return;
 	n_string_append_printf(codes,"\t((%s *)self)->%s=%s;\n",rootClassName->sysName,getClassMangle,funcName);
}


////////////////////给父类的方法赋值 原来通过new对时也赋值，现在改为全部在子类impl$后的初始化方法中赋值-----------------------------------
////////////////////new 对象时调用的是class_init_override_parent_ref现在不再调用
static tree getRtn(tree funcOrField,nboolean isField)
{
	 tree rtn=NULL_TREE;
	 rtn=TREE_TYPE(funcOrField);
	 rtn=TREE_TYPE(rtn);
	 return isField?TREE_TYPE(rtn):rtn;
}


////////////////////////-------xxxxxxxxxxxxxxxxxxxx----------------------
//如果当前类有声明，并且是私有的，不能覆盖父类。
//进入这里父类或祖先都是有声明的
static char * getCanAssignFunc(NPtrArray *childFuncsArray,ClassFunc *parentItem,char *parentSysName,char *childSysName)
{
   int i=0;
   for(i=0;i<childFuncsArray->len;i++){
      ClassFunc *childItem=(ClassFunc *)n_ptr_array_index(childFuncsArray,i);
     // printf("class_init.c getCanAssignFunc :%d %s %s parentItem:%s childItem:%s\n",
          //  i,parentSysName,childSysName,parentItem->rawMangleName,childItem->rawMangleName);
      if(strcmp(childItem->rawMangleName,parentItem->rawMangleName)==0
            && aet_utils_valid_tree(childItem->fromImplDefine)
            && !childItem->isAbstract && !childItem->isCtor && !parentItem->isCtor){

         tree rtn=getRtn(childItem->fromImplDefine,FALSE);
         tree parentRtn=getRtn(parentItem->fieldDecl,TRUE);
         nboolean returnValue=c_tree_equal (rtn,parentRtn);
         n_debug("classinit.c getCanAssignFunc 类的func定义与接口的函数名是相同的。"
               "i:%d %s %s parent:%s child:%s returnValue:%d 父类方法:%p\n",
               i,parentItem->mangleFunName,childItem->mangleFunName,parentSysName,
               childSysName,returnValue,parentItem->fieldDecl);
         if(!returnValue){
            char    *rtnChild=class_util_get_class_name(rtn);
            char    *rtnParent=class_util_get_class_name(parentRtn);
            if(rtnChild && rtnParent){
               nboolean isClassParent=  class_mgr_is_parent(class_mgr_get(),childSysName,parentSysName);
               nboolean isClassAncestors=  class_mgr_is_ancestors(class_mgr_get(),childSysName,parentSysName);
               nboolean isParent=  class_mgr_is_parent(class_mgr_get(),rtnChild,rtnParent);
               nboolean isAncestors=  class_mgr_is_ancestors(class_mgr_get(),rtnChild,rtnParent);
               //语言规范 14
               if((isClassParent && isParent) || (isClassAncestors && (isParent || isAncestors)))
                  return childItem->mangleFunName;
            }
            location_t ploc = DECL_SOURCE_LOCATION (childItem->fromImplDefine);
            error_at(ploc,"子类%qs的%qs方法与父类%qs的返回类型不匹配。",childSysName,childItem->orgiName,parentSysName);
            return NULL;
         }
         //如果有声明，并且是私有的，不覆盖父类。
         if(childItem->fieldDecl && class_func_is_private(childItem))
            return NULL;
         return childItem->mangleFunName;
      }
   }
   return NULL;
}

/**
 * 为父和他实现的接口的域方法赋值
 * 比2022-02-25之前的方法要简单很多了。原来的复杂。
 * Assign values to parent object
 */
static void assignToParent(ClassInit *self,ClassName *childName,ClassName *parent,NString *codes)
{
   if(parent==NULL)
      return ;
   NPtrArray    *childFuncsArray=func_mgr_get_funcs(func_mgr_get(),childName);
   ClassInfo    *parentInfo=class_mgr_get_class_info_by_class_name(class_mgr_get(),parent);
   NPtrArray    *parentFuncsArray=func_mgr_get_funcs(func_mgr_get(),parent);
   /**给父类的域声明赋值*/
   int i;
   for(i=0;i<parentFuncsArray->len;i++){
      ClassFunc *func=n_ptr_array_index(parentFuncsArray,i);
      if(aet_utils_valid_tree(func->fieldDecl) && !class_func_is_private(func)){
         char *implDefine=getCanAssignFunc(childFuncsArray,func,parent->sysName,childName->sysName);
         //printf("assignToParent---%s parent:%s child:%s\n",implDefine,parent->sysName,childName->sysName);
         if(implDefine!=NULL){
            //n_string_append_printf(codes,"\t((%s *)self)->%s=%s;\n",parent->sysName,func->mangleFunName,implDefine);
            if(!class_func_is_mtcs(func))
               n_string_append_printf(codes,"\t((%s *)self)->%s=%s;\n",parent->sysName,func->mangleFunName,implDefine);
            else if(class_func_is_kernel(func))
               n_string_append_printf(codes,"\t((%s *)self)->%s=(void*)\"%s\";\n",parent->sysName,func->mangleFunName,implDefine);
            else if(class_func_is_device(func))
               n_string_append_printf(codes,"\t((%s *)self)->%s=%s;\n",parent->sysName,func->mangleFunName,implDefine);
         }else{
            //处理父类有分裂声明 函数名后缀带_device 如: _Z7TSecond14abcdf2f_deviceEPN7TSecondE
            //父方法是 host device 并且是分裂出来的一定不会找到实现。如果子类有实现并且名字与父的分裂源相同。就认为可以覆盖。
            if(class_func_is_host(func) && class_func_is_device(func) && class_func_is_divide(func)){
               ClassFunc *divideSrc=class_func_get_divide_src(func);
               if(!divideSrc){
                 n_error("找不到方法%s的源头。父类:%s 当前类:%s",func->orgiName,parent->sysName,childName->sysName);
               }
               printf("find ---- %s %s\n",childName->sysName,divideSrc->rawMangleName,func->rawMangleName);
               ClassFunc *childDivideFunc=func_mgr_get_func_by_raw_mangle(func_mgr_get(),childName,func->rawMangleName);
               /*父func是一个分裂函数，用它的rawMangleName在子类中找同名的函数，如果有，直接用子类的函数名赋值父类的函数地址，
               说明子类有如下声明
               Class A{
                       __host__ __device__ set();
                       ...
                };
                */
               if(childDivideFunc){
                  n_string_append_printf(codes,"\t((%s *)self)->%s=self->%s;\n",
                        parent->sysName,func->mangleFunName,childDivideFunc->mangleFunName);
               }else{
                 //在当前类找到与父类分裂函数rawMangleName相同的声明。divideSrc rawMangleName 是原始名字，没有加_device
                  ClassFunc *childDivideFunc=func_mgr_get_func_by_raw_mangle(func_mgr_get(),childName,divideSrc->rawMangleName);
                  if(childDivideFunc){
                     //说明在当前类，没有声明，只有实现。不是 mtcs
                     printf("说明在当前类，没有声明，只有实现。%s %p isMtcs:%d\n",
                           childName->sysName,childDivideFunc->fieldDecl,class_func_is_mtcs(childDivideFunc));
                     if(!class_func_is_device(childDivideFunc)){
                        n_error("出错了在 -----assignToParent 父类:%s 当前类:%s func:%s\n",
                              parent->sysName,childName->sysName,func->mangleFunName);
                     }
                     char devicePointerVarName[256];
                     mtcs_info_create_device_func_pointer_var_name(devicePointerVarName,childName->sysName);
                     int index= func_mgr_get_device_func_index(func_mgr_get(),childName,childDivideFunc->mangleFunName);
                     n_string_append_printf(codes,"\t%s(&((%s *)self)->%s,\"%s\",%d,self->%s);\n",
                           AET_MTCS_COPY_DEVICE_FUNC_ADDRESS_FUNC_NAME,
                           parent->sysName, func->mangleFunName,devicePointerVarName,index,AET_MTCS_PLATFORM_TYPE_VAR_NAME);

                  }

                  /*
                  Class A {
                     void __host__ __device__ set();
                  }
                  impl$ A{
                     void set(){

                     }
                  }
                  Class B extends$ A{
                  }
                  impl$ B{
                    void set(){
                    }
                  }
                  */
               }
            }
         }
      }
   }
   /**给父类的接口赋值*/
   for(i=0;i<parentInfo->ifaceCount;i++){
      ClassName *iface=&(parentInfo->ifaces[i]);
      NPtrArray    *ifaceFuncsArray=func_mgr_get_funcs(func_mgr_get(),iface);
      char ifaceVarName[255];
      aet_utils_create_in_class_iface_var(iface->userName,ifaceVarName);//一定与classparser中创建的接口变量名相同
      int j;
      for(j=0;j<ifaceFuncsArray->len;j++){
         ClassFunc *func=n_ptr_array_index(ifaceFuncsArray,j);
         if(aet_utils_valid_tree(func->fieldDecl)){
            char *implDefine=getCanAssignFunc(childFuncsArray,func,iface->sysName,childName->sysName);
            if(implDefine!=NULL){
               if(!class_func_is_mtcs(func))
                  n_string_append_printf(codes,"\t(&((%s *)self)->%s)->%s=%s;\n",
                        parent->sysName,ifaceVarName,func->mangleFunName,implDefine);
               else if(class_func_is_kernel(func))
                  n_string_append_printf(codes,"\t(&((%s *)self)->%s)->%s=(void*)\"%s\";\n",
                                         parent->sysName,ifaceVarName,func->mangleFunName,implDefine);
               else if(class_func_is_device(func))
                  n_string_append_printf(codes,"\t(&((%s *)self)->%s)->%s=%s;\n",
                                    parent->sysName,ifaceVarName,func->mangleFunName,implDefine);

            }else{

               if(class_func_is_host(func) && class_func_is_device(func) && class_func_is_divide(func)){
                    ClassFunc *divideSrc=class_func_get_divide_src(func);
                    if(!divideSrc){
                      n_error("找不到方法%s的源头。父类:%s 当前类:%s",func->orgiName,parent->sysName,childName->sysName);
                    }
                    printf("find ---- %s %s\n",childName->sysName,divideSrc->rawMangleName,func->rawMangleName);
                    ClassFunc *childDivideFunc=func_mgr_get_func_by_raw_mangle(func_mgr_get(),childName,func->rawMangleName);
                    if(childDivideFunc){
                        n_string_append_printf(codes,"\t(&((%s *)self)->%s)->%s=self->%s;\n",
                               parent->sysName,ifaceVarName,func->mangleFunName,childDivideFunc->mangleFunName);
                    }else{
                       //在当前类找到与父类分裂函数rawMangleName相同的声明。divideSrc rawMangleName 是原始名字，没有加_device
                       ClassFunc *childDivideFunc=func_mgr_get_func_by_raw_mangle(func_mgr_get(),childName,divideSrc->rawMangleName);
                       if(childDivideFunc){
                          //说明在当前类，没有声明，只有实现。不是 mtcs
                          printf("说明在当前类，没有声明，只有实现。%s %p isMtcs:%d\n",
                                childName->sysName,childDivideFunc->fieldDecl,class_func_is_mtcs(childDivideFunc));
                          if(!class_func_is_device(childDivideFunc)){
                             n_error("出错了在 -----assignToParent 父类:%s 当前类:%s func:%s\n",
                                   parent->sysName,childName->sysName,func->mangleFunName);
                          }
                          char devicePointerVarName[256];
                          mtcs_info_create_device_func_pointer_var_name(devicePointerVarName,childName->sysName);
                          int index= func_mgr_get_device_func_index(func_mgr_get(),childName,childDivideFunc->mangleFunName);
                          n_string_append_printf(codes,"\t%s((&((%s *)self)->%s)->%s,\"%s\",%d,self->%s);\n",
                                AET_MTCS_COPY_DEVICE_FUNC_ADDRESS_FUNC_NAME,  parent->sysName,ifaceVarName,
                            func->mangleFunName,devicePointerVarName,index,AET_MTCS_PLATFORM_TYPE_VAR_NAME);

                       }
                    }
               }
            }
         }
      }
   }
   if(parentInfo->parentName.sysName==NULL)
      return ;
   assignToParent(self,childName,&parentInfo->parentName,codes);
}

/**
 * 用当前类的方法给父类的方法赋值。
 */
static char *modifyParentMethod(ClassInit *self,ClassName *className)
{
   ClassInfo *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   if(info==NULL){
      return NULL;
   }
   if(info->parentName.sysName==NULL)
      return NULL;
   NString *codes=n_string_new("");
   assignToParent(self,className,&info->parentName,codes);
   if(codes->len==0){
      n_string_free(codes,TRUE);
      return NULL;
   }
   return  n_string_free(codes,FALSE);
}

/**
 * 给出一个函数名rawMangleName
 * 找出来自那个接口的ClassFunc
 */
static ClassFunc *getInterfaceFunc(ClassName *className,char *rawMangleName)
{
   ClassInfo *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   /*本类的接口方法个数*/
   int i;
   for(i=0;i<info->ifaceCount;i++){
      ClassName *iface=&(info->ifaces[i]);
      NPtrArray *funcArray=func_mgr_get_funcs(func_mgr_get(),iface);
      if(funcArray!=NULL){
         int j;
         for(j=0;j<funcArray->len;j++){
            ClassFunc *func=n_ptr_array_index(funcArray,j);
            if(!strcmp(func->rawMangleName,rawMangleName))
                  return func;
         }
      }
   }
   return NULL;
}


static char *FREE_CHILD_NAME="free_child";
static char *GET_CLASS="getClass";
/**
 * 不要检查保留的方法
 * 原型 reserveField funcheck.c
 */
static nboolean reserveField(ClassFunc *func)
{
    if(!strcmp(func->orgiName,FREE_CHILD_NAME))
      return TRUE;
    if(!strcmp(func->orgiName,GET_CLASS))
      return TRUE;
    return FALSE;
}


static ClassFunc *findParentImplInterface(ClassInit *self,ClassInfo *info,ClassName *className,ClassFunc *func,char **at)
{
   ClassFunc *interfaceMethod=getInterfaceFunc(className,func->rawMangleName);
   if(interfaceMethod==NULL){
      n_error("在类%s中不可能找不到接口方法:%s\n",className->sysName,func->rawMangleName);
   }
   char *atSysName=NULL;
   n_debug("find interface ---%s %s %s\n",className->sysName,func->rawMangleName,interfaceMethod->mangleFunName);

   //从父类找接口实现的方法或声明。
   ClassFunc *impl = func_mgr_get_interface_impl_from_parent(func_mgr_get(), &info->parentName, interfaceMethod,&atSysName);
   location_t  implLoc=class_mgr_get_impl_location(class_mgr_get(),className);

   //找父类是不是有该函数的实现,如果没有报错
   if(impl==NULL && !class_info_is_abstract_class(info)){
      error_at(implLoc,"类%qs 没有实现接口 %qs 的方法%qs !",className->userName,interfaceMethod->className->userName,func->orgiName);
   }else if(impl==NULL && class_info_is_abstract_class(info)){
      n_info("抽象类%s没有实现接口%s的方法%s。",className->userName,interfaceMethod->className->userName,interfaceMethod->orgiName);
   }else{
      if(class_func_is_mtcs(impl) && !class_func_is_mtcs(func)){
         error("类%qs声明的方法%qs就设备函数，但类%qs实现的接口函数不是设备函数。",atSysName,func->orgiName,className->sysName);
      }
      if(!class_func_is_mtcs(impl) && class_func_is_mtcs(func)){
         error_at(info->implLoc,"类%qs声明的方法%qs是主机函数，但类%qs实现的接口函数是设备函数。",atSysName,func->orgiName,className->sysName);
      }
      if(class_func_is_mtcs(impl) && class_func_is_mtcs(func)){
         if(class_func_get_mtcs_type(impl)!=class_func_get_mtcs_type(func))
           error("类%qs声明的方法%qs与类%qs实现的接口函数都是设备函数，但类型不一样。",atSysName,func->orgiName,className->sysName);
      }
      *at=atSysName;
      return impl;
   }
   return NULL;
}


static void createKernelMethodCodes(ClassInit *self,ClassName *className,ClassInfo *info,ClassFunc *item,NString *codes)
{
   FuncMgr *funcMgr=func_mgr_get();
   nboolean define = aet_utils_valid_tree(item->fromImplDefine);
   nboolean isAbstract=class_info_is_abstract_class(info);
   if(define){
      if(class_func_is_abstract(item)){
         error("抽象方法%s，不能在本类%s实现。",item->orgiName,className->sysName);
      }
      n_string_append_printf(codes,"\tself->%s=(void*)\"%s\";\n",item->mangleFunName,item->mangleFunName);
   }else{
      if(class_func_is_abstract(item)){
         n_string_append_printf(codes,"\tself->%s=NULL;\n",item->mangleFunName);
      }else{
         if(item->fromInterface){
            //来自接口，但没有定义，到父组件中找
            ClassFunc *interfaceMethod=getInterfaceFunc(className,item->rawMangleName);
            if(interfaceMethod==NULL){
               n_error("在类%s中不可能找不到接口方法:%s\n",className->sysName,item->orgiName);
            }
            char *atSystem=NULL;
            ClassFunc *parentFunc=findParentImplInterface(self,info,className,item,&atSystem);
            if(parentFunc){
               n_string_append_printf(codes,"\tself->%s=((%s*)self)->%s;\n",
                     item->mangleFunName,atSystem, parentFunc->mangleFunName);
            }else{
               error("类%s没有实现接口%s中的方法%s\n",
                     className->sysName,interfaceMethod->className->sysName,interfaceMethod->orgiName);
            }
         }else{
            error("类%s中的方法%s，没有实现22。",className->sysName,item->orgiName);
         }
      }
   }
}

/**
 * 给类中的设备函数赋值函数地址值，该值是从设备地址变为主机地址
 * 在cuda平台调用的是这个函数 cuMemcpyDtoH
 * 生成的源代码像这样:  mtcs_copy_device_func_address((void*)&self->_Z6TFirst7getdataEPN6TFirstEf,
 *                                         "_TFirst_deviceFuncPointers",0,self->mtcsPlatformType);
 * _Z6TFirst7getdataEPN6TFirstEf 是类中的设备函数指针。
 * _TFirst_deviceFuncPointers 是类中所有设备函数在某个平台的函数地址数组变量名。它保存所有设备函数地址。
 * 在cuda平台它定义的源代码像这样 .global .align 8 .u64 _TFirst_deviceFuncPointers[1] = { _Z6TFirst7getdataEPN6TFirstEf };
 * 0 是 _Z6TFirst7getdataEPN6TFirstEf在 _TFirst_deviceFuncPointers的索引值。
 */
static void createDeviceMethodCodes(ClassInit *self,char *devicePointerVarName,
      ClassName *className,ClassInfo *info,ClassFunc *item,NString *codes)
{
   FuncMgr *funcMgr=func_mgr_get();
   nboolean define = aet_utils_valid_tree(item->fromImplDefine);
   nboolean isAbstract=class_info_is_abstract_class(info);
   n_debug("createDeviceMethodCodes 00 define:%d isAbstract:%d %s %s\n",define,isAbstract,className->sysName,devicePointerVarName);
   if(define){
      if(class_func_is_abstract(item)){
         error("抽象方法%s，不能在本类%s实现。",item->orgiName,className->sysName);
      }
      int index=func_mgr_get_device_func_index(funcMgr,className,item->mangleFunName);
      if(index<0)
           n_error("在类%s中，设备函数%s没有实现。未知错误！",className->sysName,item->mangleFunName);
      if((class_func_is_ctor(item) || class_func_is_unref(item) || class_func_is_finalized(item))
            && class_func_is_device(item))
         return;
      n_string_append_printf(codes,"\t%s((void*)&self->%s,\"%s\",%d,self->%s);\n",
            AET_MTCS_COPY_DEVICE_FUNC_ADDRESS_FUNC_NAME,
              item->mangleFunName,devicePointerVarName,index,AET_MTCS_PLATFORM_TYPE_VAR_NAME);
   }else{
      if(class_func_is_abstract(item)){
         n_string_append_printf(codes,"\tself->%s=NULL;\n",item->mangleFunName);
      }else{
         if(item->fromInterface){
            //来自接口，但没有定义，到父组件中找
            ClassFunc *interfaceMethod=getInterfaceFunc(className,item->rawMangleName);
            if(interfaceMethod==NULL){
               n_error("在类%s中不可能找不到接口方法:%s\n",className->sysName,item->orgiName);
            }
            char *atSystem=NULL;
            ClassFunc *parentFunc=findParentImplInterface(self,info,className,item,&atSystem);
            if(parentFunc){
               n_string_append_printf(codes,"\tself->%s=((%s*)self)->%s;\n",
                     item->mangleFunName,atSystem, parentFunc->mangleFunName);
            }else{
               error("类%s没有实现接口%s中的方法%s\n",
                     className->sysName,interfaceMethod->className->sysName,interfaceMethod->orgiName);
            }
         }else{
            error("类%s中的方法%s，没有实现。",className->sysName,item->orgiName);
         }
      }
   }
}

static void createDivideDeviceMethodCodes(ClassInit *self,char *devicePointerVarName,
      ClassName *className,ClassInfo *info,ClassFunc *item,NString *codes)
{
   FuncMgr *funcMgr=func_mgr_get();
   nboolean define = aet_utils_valid_tree(item->fromImplDefine);
   nboolean isAbstract=class_info_is_abstract_class(info);
   ClassFunc *divideSrc=class_func_get_divide_src(item);
   if(!divideSrc){
      n_error("找不到分裂方法%s的源头。",item->orgiName);
   }
   int index=func_mgr_get_device_func_index(funcMgr,className,divideSrc->mangleFunName);
   printf("createDivideDeviceMethodCodes 00 %d %s\n",index,divideSrc->mangleFunName);
   if(index>=0){
      if(class_func_is_abstract(item)){
         error("抽象方法%s，不能在本类%s实现。",item->orgiName,className->sysName);
      }
      if((class_func_is_ctor(item) || class_func_is_unref(item) || class_func_is_finalized(item))
            && class_func_is_device(item))
        return;
      n_string_append_printf(codes,"\t%s(&self->%s,\"%s\",%d,self->%s);\n",
            AET_MTCS_COPY_DEVICE_FUNC_ADDRESS_FUNC_NAME,
            item->mangleFunName,devicePointerVarName,index,AET_MTCS_PLATFORM_TYPE_VAR_NAME);
      return;
   }

   if(class_func_is_abstract(item)){
      n_string_append_printf(codes,"\tself->%s=NULL;\n",item->mangleFunName);
   }else{
      if(item->fromInterface){
         //来自接口，但没有定义，到父组件中找
         ClassFunc *interfaceMethod=getInterfaceFunc(className,item->rawMangleName);
         if(interfaceMethod==NULL){
            n_error("在类%s中不可能找不到接口方法:%s\n",className->sysName,item->orgiName);
         }
         char *atSystem=NULL;
         ClassFunc *parentFunc=findParentImplInterface(self,info,className,item,&atSystem);
         if(parentFunc){
            n_string_append_printf(codes,"\tself->%s=((%s*)self)->%s;\n",item->mangleFunName,atSystem, parentFunc->mangleFunName);
         }else{
            error("类%s没有实现接口%s中的方法%s\n",className->sysName,interfaceMethod->className->sysName,interfaceMethod->orgiName);
         }
      }else{
         error("类%s中的方法%s，没有实现44。",className->sysName,item->orgiName);
      }
   }
}

/**
 * 优化带泛型块的函数的调用，主要是函数被复制一份，内部原泛型块的调用点（函数指针）
 * 被替换成了泛型块函数调用
 */
static void optimizeGenericCall(ClassInit *self,ClassName *className,NString *codes)
{
   if(!className)
      return;
   ClassInfo *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   if(!class_info_is_generic_class(info))
      return;
   NPtrArray    *array = func_mgr_get_funcs(func_mgr_get(),className);
   if(!array || array->len==0)
      return;
   int modelCount = generic_model_get_count(info->genericModel);
   int i;
   int count = 0;
   for(i=0;i<array->len;i++){
      ClassFunc *func=n_ptr_array_index(array,i);
      if(!class_func_is_normal(func)
            || !class_func_have_generic_block(func)
            || !func->fromImplDefine || !func->fieldDecl)
         continue;
      //生成代码
      if(count == 0)
         n_string_append_printf(codes,"\tvoid *funcWithGbAdd = %s",AET_GENERIC_FUNC_WITH_GB_ADDRESS);
      else
         n_string_append_printf(codes,"\tfuncWithGbAdd = %s",AET_GENERIC_FUNC_WITH_GB_ADDRESS);

      n_string_append_printf(codes,"(self->_generic_1234_array,%d,\"%s\",\"%s\");\n",
            modelCount,className->sysName,func->mangleFunName);
      n_string_append(codes,"\tif(funcWithGbAdd)\n");
      n_string_append_printf(codes,"\t\tself->%s = funcWithGbAdd;\n",func->mangleFunName);
      count++;
   }
}

////////--------------------类函数表----------------------------
/**
 * 创建类的函数表名
 */
void class_init_create_func_table_name(char *name,char *sysName)
{
   sprintf(name,"_%s_func_table_123",sysName);
}

void class_init_create_func_table_name_for_string(char *name,char *sysName)
{
   sprintf(name,"_%s_func_table_string",sysName);
}

/**
 * 创建函数表变量
 * 如:extern unsigned long  functable[]; 大小不定
 */
tree  class_init_create_func_table_decl(ClassInit *self,location_t loc,ClassName *className)
{
   char varName[256];
   class_init_create_func_table_name(varName,className->sysName);
   tree decl = lookup_name(get_identifier(varName));
   if(decl)
      return decl;
   tree array_type = build_array_type(long_unsigned_type_node,NULL_TREE);
   decl = build_decl(loc,VAR_DECL,get_identifier(varName),array_type);
   TREE_PUBLIC(decl) = 1;
   DECL_EXTERNAL(decl) = 1;
   DECL_ARTIFICIAL (decl) = 1;
   TREE_STATIC(decl) = 0;
   DECL_CONTEXT(decl) = NULL_TREE;
   pushdecl(decl);
   return decl;
}

#define DEFINE 0
#define DIVIDE 1
#define DEFINE_NOFIELD 2 //类有定义没有声明

typedef struct _SuperData{
   char *sysName;
   ClassFunc *func;
   char  type;//0 host 1 kenrel 2 device 3 device_host 4 parent;
   char *parentVarName;
   int index;    //在全部fields的位置
   int parentPos;//定义来自父类的位置
}SuperData;

static void getDeviceAddrss(ClassFunc *define,char *device)
{
   //是第几个设备函数，需要与_TFirst_deviceFuncPointers[]={_Z6TFirst9setdeviceEPN6TFirstE};中的元素位置统一
   char devicePointerVarName[256];
   mtcs_info_create_device_func_pointer_var_name(devicePointerVarName,define->className->sysName);
   n_debug("classinit.c getDeviceAddrss %s %s\n",devicePointerVarName,define->mangleFunName);
   int index= func_mgr_get_device_func_index(func_mgr_get(),define->className,define->mangleFunName);
   if(index>=0){
      sprintf(device,"%d_%s",index,devicePointerVarName);
   }else{
      n_error("找不到设备函数:%s\n",define->mangleFunName);
   }
}

static void fill(NString *codes,ClassFunc *func,nboolean nofield)
{
   char *command = "/*DEFINE*/";
   if(nofield)
      command="/*DEFINE_NOFIELD*/";
   if(!class_func_is_mtcs(func)){
      n_string_append_printf(codes,"\t\t(unsigned long)%s,%s\n",func->mangleFunName,command);
   } else if(class_func_is_kernel(func)){
      n_string_append_printf(codes,"\t\t(unsigned long)\"%s\",%s\n",func->mangleFunName,command);
   }else if(class_func_is_device(func)){
      if(class_func_is_host(func)){
         if(class_func_is_divide(func)){
            char device[256];
            getDeviceAddrss(func,device);
            n_string_append_printf(codes,"\t\t(unsigned long)\"%s\",%s\n",device,command);
         }else{
            //当作主机函数处理
            n_string_append_printf(codes,"\t\t(unsigned long)%s,%s\n",func->mangleFunName,command);
         }
      }else{
         //是纯粹的设备函数
         char device[256];
         getDeviceAddrss(func,device);
         n_string_append_printf(codes,"\t\t(unsigned long)\"%s\",%s\n",device,command);
      }
   }
}

static void createCodes(NString *codes,SuperData *d)
{
   ClassFunc *func = d->func;
   if(d->type == DEFINE){
      fill(codes,func,FALSE);
   }else if(d->type == DIVIDE){
      ClassFunc *divideSrc=class_func_get_divide_src(func);
      char devicePointerVarName[256];
      mtcs_info_create_device_func_pointer_var_name(devicePointerVarName,func->className->sysName);
      int index= func_mgr_get_device_func_index(func_mgr_get(),func->className,divideSrc->mangleFunName);
      char deviceAddStr[256];
      sprintf(deviceAddStr,"%d_%s",index,devicePointerVarName);
      //生成 _TFirst__superDeviceAddressArray="0_TFirst_deviceFuncPointers";
      n_string_append_printf(codes,"\t\t(unsigned long )\"%s\",/*DIVIDE*/\n",deviceAddStr);
   }else if(d->type == DEFINE_NOFIELD){
      fill(codes,func,TRUE);
   }
}

/**
 *AObjec
 * ^
 * |
 * AIData
 * ^
 * |
 * FaceData
 * 获取从AObject到FaceData的类信息。
 * 再通过类信息获取类的函数。
 */
static nboolean findParent(ClassName *className,ClassFunc *func)
{
   ClassInfo *info = class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   ClassName *parent = &info->parentName;
   if(parent->sysName){
      NPtrArray    *funcParentArray=func_mgr_get_funcs(func_mgr_get(),parent);
      int i;
      for(i=0;i<funcParentArray->len;i++){
         ClassFunc *p=n_ptr_array_index(funcParentArray,i);
         if(p->fieldDecl && strcmp(p->rawMangleName,func->rawMangleName)==0){
            return TRUE;
         }
      }
   }else{
      return FALSE;
   }
   return findParent(parent,func);
}

/**
 * 创建类的函数表
 * 生成两个变量如下：
   unsigned long _com_ai_llm_LayerNorm_func_table_123[6] = {
   (unsigned long)_Z9LayerNorm14getParamsCountEPN9LayerNormE,
   ...
   };
   char  _com_ai_llm_LayerNorm_func_table_string[] = "_Z014getParamsCountEv-_Z9LayerNorm14getParamsCountEPN9LayerNormE,
   ...
   ";
 */
char *class_init_create_func_table_codes(ClassInit *self,ClassName *className)
{
   ClassInfo    *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   NPtrArray    *funcArray=func_mgr_get_funcs(func_mgr_get(),className);
   SuperData datas[funcArray->len];
   int count = 0;
   int i;
   // 1.更新有声明有定义的本类，如果是普通类有声明一定有定义。如果是抽象类有声明可以没有定义。
   //分两次循环，保证连续保存
   for(i=0;i<funcArray->len;i++){
      ClassFunc *func = n_ptr_array_index(funcArray,i);
      //2.更新本类。
      if(!class_func_have_super(func) || class_func_is_private(func) || class_func_is_abstract(func))
         continue;
      if(aet_utils_valid_tree(func->fieldDecl)){
         if(func->fromInterface){
                    //不能确定，因为可以不在本类中实现,如果有实现也不加入函数表中，可以与class_init_get_func_table_index
                    //中的查找条件相同
            //printf("来自接口，不进函数表 ----- %p %s %d\n",
                 // func->fromImplDefine,func->mangleFunName,class_func_is_divide(func));
            continue;
         }
         gcc_assert(aet_utils_valid_tree(func->fromImplDefine) || class_func_is_divide(func));
         //n_debug("class_init_create_func_table_codes 00 生成代码 i:%d %s\n",i,func->mangleFunName);
         if(!class_func_is_divide(func)){
            //n_debug("class_init_create_func_table_codes 11 生成代码 i:%d %s\n",i,func->mangleFunName);
            SuperData d={className->sysName,func,DEFINE,NULL,count,-1};
            datas[count]= d;
         }else{
           // n_debug("class_init_create_func_table_codes 22 分裂函数 i:%d %s\n",i,func->mangleFunName);
            SuperData d={className->sysName,func,DIVIDE,NULL,count,-1};
            datas[count]= d;
         }
         count++;
      }
   }

   for(i=0;i<funcArray->len;i++){
      ClassFunc *func = n_ptr_array_index(funcArray,i);
      if(!class_func_have_super(func) || class_func_is_private(func) || class_func_is_abstract(func))
         continue;
      if(!aet_utils_valid_tree(func->fieldDecl) && aet_utils_valid_tree(func->fromImplDefine)){
         nboolean parentDecl = findParent(className,func);
         if(parentDecl){
            SuperData d={className->sysName,func,DEFINE_NOFIELD,NULL,count,count};
            datas[count]= d;
            count++;
         }
      }
   }

   NString *codes = n_string_sized_new(512);
   char classFuncTableName[255];
   class_init_create_func_table_name(classFuncTableName,className->sysName);
   n_string_append_printf(codes,"unsigned long %s[%d] = {\n",classFuncTableName,count);
   //生成代码
   for(i=0;i<count;i++){
      createCodes(codes,&datas[i]);
   }
   n_string_append(codes,"};\n");

   char classFuncTableNameString[255];
   class_init_create_func_table_name_for_string(classFuncTableNameString,className->sysName);

   n_string_append_printf(codes,"char  %s[] = \"",classFuncTableNameString);
   for(i=0;i<count;i++){
      n_string_append_printf(codes,"%s-%s",datas[i].func->rawMangleName , datas[i].func->mangleFunName);
      if(i<count-1)
         n_string_append(codes,",");
   }
   n_string_append(codes,"\";\n");
   return n_string_free(codes,FALSE);
}

/**
 * 获取函数 rawMangleName 在类 className中的位置
 * 一定与 class_init_create_func_table_codes中的位置是对应
 */
int class_init_get_func_table_index(ClassInit *self,ClassName *className,char *rawMangleName)
{
   ClassInfo    *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   NPtrArray    *funcArray=func_mgr_get_funcs(func_mgr_get(),className);
   int count = 0;
   int i;
   // 1.更新有声明有定义的本类，如果是普通类有声明一定有定义。如果是抽象类有声明可以没有定义。所以funcAddressArray本类有部分可能是0
   for(i=0;i<funcArray->len;i++){
      ClassFunc *func = n_ptr_array_index(funcArray,i);
      //2.更新本类。
      if(!class_func_have_super(func) || class_func_is_private(func) || class_func_is_abstract(func))
         continue;
      if(aet_utils_valid_tree(func->fieldDecl)){
         if(func->fromInterface){
            //不能确定，因为可以不在本类中实现
            continue;
         }
         if(strcmp(func->rawMangleName,rawMangleName)==0)
            return count;
         count++;
      }
   }
   return -1;
}

//----------------------新版创建初始化函数 改为类中的静态方法实现---------------

//创建类中的静态初始化函数声明
//如: AObject * TFirst_init_object(TFirst *self);
void class_init_create_static_init_func_decl(ClassInit *self,ClassName *className,NString *codes)
{
   ClassInfo *info = class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   nboolean  haveDevice = func_mgr_have_device_func(func_mgr_get(),className);
   if(!haveDevice){
      //找父类是否有device
      while(info->parentName.sysName){
         haveDevice = func_mgr_have_device_func(func_mgr_get(),className);
         if(haveDevice)
            break;
         info = class_mgr_get_class_info_by_class_name(class_mgr_get(),&info->parentName);
      }
   }

   char funcName[256];
   aet_utils_create_init_method(className->sysName,funcName);
   n_string_append_printf(codes,"public$ static  AObject * %s(%s *self);\n",funcName,className->userName);
   if(haveDevice){
      char deviceFuncName[256];
      aet_utils_create_init_method_for_device(className->sysName,deviceFuncName);
      n_string_append_printf(codes,"public$ static __device__  AObject * %s(%s *self);\n",
            deviceFuncName,className->userName);
   }
}

/**
 * 为普通函数赋值
 */
static void createNormalMethodCodes(ClassInit *self,ClassName *className,ClassInfo *info,ClassFunc *item,NString *codes)
{
   FuncMgr *funcMgr=func_mgr_get();
   nboolean define = aet_utils_valid_tree(item->fromImplDefine);
   nboolean isAbstract=class_info_is_abstract_class(info);
   //printf("createNormalMethodCodes-- %d %s %s\n",define,className->sysName,item->orgiName);
   if(define){
      if(class_func_is_abstract(item)){
         error("抽象方法%s，不能在本类%s实现。",item->orgiName,className->sysName);
      }
      n_string_append_printf(codes,"\tself->%s=%s;\n",item->mangleFunName,item->mangleFunName);
   }else{
      if(class_func_is_abstract(item)){
         n_string_append_printf(codes,"\tself->%s=NULL;\n",item->mangleFunName);
      }else{
         //来自接口，但没有定义，到父组件中找
         if(reserveField(item))
            return;
         if(class_func_is_finalized(item) || class_func_is_unref(item)){
            n_string_append_printf(codes,"\tself->%s=%s;\n",item->mangleFunName,item->mangleFunName);
            return;
         }

         if(class_func_is_default_ctor(item)){
            n_string_append_printf(codes,"\tself->%s=%s;\n",item->mangleFunName,item->mangleFunName);
            return;
         }

         ClassFunc *interfaceMethod=getInterfaceFunc(className,item->rawMangleName);
         if(interfaceMethod==NULL){
            n_error("在类%s中不可能找不到接口方法:%s\n",className->sysName,item->orgiName);
         }
         char *atSystem=NULL;
         ClassFunc *parentFunc=findParentImplInterface(self,info,className,item,&atSystem);
         if(parentFunc){
            if(parentFunc->fieldDecl && parentFunc->fromImplDefine) //说明父类与本类在同一个c文件中定义
               n_string_append_printf(codes,"\tself->%s=%s;\n",item->mangleFunName,parentFunc->mangleFunName);
            else if(parentFunc->fieldDecl && !parentFunc->fromImplDefine)
               n_string_append_printf(codes,"\tself->%s=((%s*)self)->%s;\n",item->mangleFunName,
                     atSystem, parentFunc->mangleFunName);
            else if(!parentFunc->fieldDecl && parentFunc->fromImplDefine)
               n_string_append_printf(codes,"\tself->%s=%s;\n",item->mangleFunName,parentFunc->mangleFunName);
         }else{
            if(!class_info_is_abstract_class(info)) //不是抽象类，必须实现接口
               error_at(info->implLoc,"类%s没有实现接口%s中的方法%s。\n",
                        className->sysName,interfaceMethod->className->sysName,interfaceMethod->orgiName);
         }
      }
   }
}

/**
 * 生成给类中声明的函数赋值的代码。
 * self->_Z3Abc7getName=_Z3Abc7getName;
 */
static char *createFieldModifyCodes(ClassInit *self,ClassName *className)
{
   FuncMgr *funcMgr=func_mgr_get();
   NPtrArray *array=func_mgr_get_funcs(funcMgr,className);
   if(array==NULL)
      return NULL;
   char devicePointerVarName[256];
   mtcs_info_create_device_func_pointer_var_name(devicePointerVarName,className->sysName);
   ClassInfo *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   NString *codes=n_string_new("");
   int i;
   for(i=0;i<array->len;i++){
      ClassFunc *item=(ClassFunc *)n_ptr_array_index(array,i);
      if(aet_utils_valid_tree(item->fieldDecl)){
         if(!class_func_is_mtcs(item))
            createNormalMethodCodes(self,className,info,item,codes);
         else if(class_func_is_kernel(item))
             createKernelMethodCodes(self,className,info,item,codes);
         else if(class_func_is_device(item) && !class_func_is_host(item))
            createDeviceMethodCodes(self,devicePointerVarName,className,info,item,codes);
         else if(class_func_is_device(item) && class_func_is_host(item)){
            if(!class_func_is_divide(item)){
               createNormalMethodCodes(self,className,info,item,codes);
            }else{
               createDivideDeviceMethodCodes(self,devicePointerVarName,className,info,item,codes);
            }
         }else
            n_error("未知类型%s。",item->orgiName);
      }
   }
   return n_string_free(codes,FALSE);
}


/***
 * 创建类静态初始化函数定义代码
 */
void class_init_create_static_init_func_define(ClassInit *self,ClassName *className,NString *codes)
{
   c_parser *parser=self->parser->parser;
   ClassImpl *classImpl=class_impl_get();
   ClassInfo *info= class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   int i;
   char initMethod[256];
   aet_utils_create_init_method(className->sysName,initMethod);
   ClassFunc *initFunc = func_mgr_get_static_init_method(func_mgr_get(),className->sysName,initMethod);
   n_string_append_printf(codes,"AObject * %s(%s *self)\n{\n",initMethod,className->sysName);
   if(info->parentName.sysName){
      char parentInitMethod[256];
      aet_utils_create_init_method(info->parentName.sysName,parentInitMethod);
      n_string_append_printf(codes,"\t%s.%s((%s *)self);\n",
            info->parentName.userName,parentInitMethod,info->parentName.sysName);
   }
   char *modify=createFieldModifyCodes(self,className);
   if(modify){
      n_string_append(codes,modify);
      n_free(modify);
   }
   //接口
   char *ifaceCodes=class_interface_create_codes(classImpl->classInterface,className);
   //接口在这里加入
   if(ifaceCodes!=NULL){
      n_string_append(codes,ifaceCodes);
      n_free(ifaceCodes);
   }
   //生成  ((debug_AObject *)self)->_Z7AObject10free_childEPN7AObjectE=_Z6TFirst22TFirst_unref_290629480EPN6TFirstE;
   fillFreeChildMethodForAObject(className,codes);
   //生成  ((debug_AObject *)self)->_Z7AObject8getClassEPN7AObjectE=_Z6TFirst9get_classEPN6TFirstE;
   ClassFunc * ret = func_mgr_get_static_get_class(func_mgr_get(),className);
   fillGetClassMethodForAObject(className,ret->mangleFunName,codes);
   //生成 覆盖父类方法的代码
   char *newCodes=modifyParentMethod(self,className);
   if(newCodes!=NULL){
      n_string_append(codes,newCodes);
      n_free(newCodes);
   }
   //调用第三版super内部函数
   optimizeGenericCall(self,className,codes);
   n_string_append(codes,"\treturn (AObject*)self;\n");
   n_string_append(codes,"}\n");
}

ClassInit *class_init_new()
{
	ClassInit *self = n_slice_alloc0 (sizeof(ClassInit));
	classInitInit(self);
	self->parser = aet_parser_get();
	return self;
}

////////////////////设备初始化函数定义-------------------------------

static void createDeviceMethodCodes_for_device(ClassInit *self,char *devicePointerVarName,
      ClassName *className,ClassInfo *info,ClassFunc *item,NString *codes)
{
   FuncMgr *funcMgr=func_mgr_get();
   nboolean define = aet_utils_valid_tree(item->fromImplDefine);
   nboolean isAbstract=class_info_is_abstract_class(info);
   n_debug("createDeviceMethodCodes_for_device 00 define:%d isAbstract:%d %s %s\n",
         define,isAbstract,className->sysName,devicePointerVarName);
   if(define){
      if(class_func_is_abstract(item)){
         error("抽象方法%s，不能在本类%s实现。",item->orgiName,className->sysName);
      }
      int index=func_mgr_get_device_func_index(funcMgr,className,item->mangleFunName);
      if(index<0)
           n_error("在类%s中，设备函数%s没有实现。未知错误！",className->sysName,item->mangleFunName);
      n_string_append_printf(codes,"\tself->%s = %s;\n",item->mangleFunName,item->mangleFunName);
   }else{
      if(class_func_is_abstract(item)){
         n_string_append_printf(codes,"\tself->%s=NULL;\n",item->mangleFunName);
      }else{
         if(item->fromInterface){
            //来自接口，但没有定义，到父组件中找
            ClassFunc *interfaceMethod=getInterfaceFunc(className,item->rawMangleName);
            if(interfaceMethod==NULL){
               n_error("在类%s中不可能找不到接口方法:%s\n",className->sysName,item->orgiName);
            }
            char *atSystem=NULL;
            ClassFunc *parentFunc=findParentImplInterface(self,info,className,item,&atSystem);
            if(parentFunc){
               n_string_append_printf(codes,"\tself->%s=((%s*)self)->%s;\n",
                     item->mangleFunName,atSystem, parentFunc->mangleFunName);
            }else{
               error("类%s没有实现接口%s中的方法%s\n",
                     className->sysName,interfaceMethod->className->sysName,interfaceMethod->orgiName);
            }
         }else{
            error("类%s中的方法%s，没有实现。",className->sysName,item->orgiName);
         }
      }
   }
}

static void createDivideDeviceMethodCodes_for_device(ClassInit *self,char *devicePointerVarName,
      ClassName *className,ClassInfo *info,ClassFunc *item,NString *codes)
{
   FuncMgr *funcMgr=func_mgr_get();
   nboolean define = aet_utils_valid_tree(item->fromImplDefine);
   nboolean isAbstract=class_info_is_abstract_class(info);
   ClassFunc *divideSrc=class_func_get_divide_src(item);
   if(!divideSrc){
      n_error("找不到分裂方法%s的源头。",item->orgiName);
   }
   int index=func_mgr_get_device_func_index(funcMgr,className,divideSrc->mangleFunName);
   //printf("createDivideDeviceMethodCodes 00 %d %s\n",index,divideSrc->mangleFunName);
   if(index>=0){
      if(class_func_is_abstract(item)){
         error("抽象方法%s，不能在本类%s实现。",item->orgiName,className->sysName);
      }
      n_string_append_printf(codes,"\tself->%s = %s;\n",item->mangleFunName, divideSrc->mangleFunName);
      return;
   }

   if(class_func_is_abstract(item)){
      n_string_append_printf(codes,"\tself->%s=NULL;\n",item->mangleFunName);
   }else{
      if(item->fromInterface){
         //来自接口，但没有定义，到父组件中找
         ClassFunc *interfaceMethod=getInterfaceFunc(className,item->rawMangleName);
         if(interfaceMethod==NULL){
            n_error("在类%s中不可能找不到接口方法:%s\n",className->sysName,item->orgiName);
         }
         char *atSystem=NULL;
         ClassFunc *parentFunc=findParentImplInterface(self,info,className,item,&atSystem);
         if(parentFunc){
            n_string_append_printf(codes,"\tself->%s=((%s*)self)->%s;\n",
                  item->mangleFunName,atSystem, parentFunc->mangleFunName);
         }else{
            error("类%s没有实现接口%s中的方法%s\n",
                  className->sysName,interfaceMethod->className->sysName,interfaceMethod->orgiName);
         }
      }else{
         error("类%s中的方法%s，没有实现55。",className->sysName,item->orgiName);
      }
   }
}

static char *createFieldModifyCodes_for_device(ClassInit *self,ClassName *className)
{
   FuncMgr *funcMgr=func_mgr_get();
   NPtrArray *array=func_mgr_get_funcs(funcMgr,className);
   if(array==NULL)
      return NULL;
   char devicePointerVarName[256];
   mtcs_info_create_device_func_pointer_var_name(devicePointerVarName,className->sysName);
   ClassInfo *info=class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   NString *codes=n_string_new("");
   int i;
   for(i=0;i<array->len;i++){
      ClassFunc *item=(ClassFunc *)n_ptr_array_index(array,i);
      if(aet_utils_valid_tree(item->fieldDecl)){
         if(!class_func_is_mtcs(item) || class_func_is_kernel(item))
               ;
         else if(class_func_is_device(item) && !class_func_is_host(item))
            createDeviceMethodCodes_for_device(self,devicePointerVarName,className,info,item,codes);
         else if(class_func_is_device(item) && class_func_is_host(item)){
            if(!class_func_is_divide(item)){
               ;
            }else{
               createDivideDeviceMethodCodes_for_device(self,devicePointerVarName,className,info,item,codes);
            }
         }else
            n_error("未知类型%s。",item->orgiName);
      }
   }
   return n_string_free(codes,FALSE);
}

/***
 * 为设备函数中创建对象创建类静态初始化函数定义代码
 */
void class_init_create_static_init_func_define_for_device(ClassInit *self,ClassName *className,NString *codes)
{
   c_parser *parser=self->parser->parser;
   ClassImpl *classImpl=class_impl_get();
   ClassInfo *info= class_mgr_get_class_info_by_class_name(class_mgr_get(),className);
   int i;
   char initMethod[256];
   aet_utils_create_init_method_for_device(className->sysName,initMethod);
   ClassFunc *initFunc = func_mgr_get_static_init_method(func_mgr_get(),className->sysName,initMethod);
   if(initFunc==NULL)
      return;
   n_string_append_printf(codes,"__device__ AObject * %s(%s *self)\n{\n",initMethod,className->sysName);
   //取从AObject到 className的类信息 (从小到大)
   ClassInfo *infos[10];
   int parentCount=class_mgr_get_class_info_asc(class_mgr_get(),className,infos);
   for(i=0;i<parentCount-1;i++){
      char *sysName = infos[i]->className.sysName;
      aet_utils_create_init_method_for_device(sysName,initMethod);
      ClassFunc *parentInitFunc = func_mgr_get_static_init_method(func_mgr_get(),sysName,initMethod);
      if(parentInitFunc==NULL)
         continue;
      n_string_append_printf(codes,"\t%s.%s((%s *)self);\n",
            infos[i]->className.userName,initMethod,infos[i]->className.userName);
   }

   char *modify=createFieldModifyCodes_for_device(self,className);
   if(modify){
      n_string_append(codes,modify);
      n_free(modify);
   }

   //接口
   char *ifaceCodes=class_interface_create_codes(classImpl->classInterface,className);
   //接口在这里加入
   if(ifaceCodes!=NULL){
      n_string_append(codes,ifaceCodes);
      n_free(ifaceCodes);
   }

   n_string_append(codes,"\treturn (AObject*)self;\n");
   n_string_append(codes,"}\n");
}

