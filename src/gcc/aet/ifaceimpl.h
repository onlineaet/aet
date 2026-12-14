/*
   Copyright (C) 2022 guiyang wangyong co.,ltd.

This impl is part of AET.

AET is free software; you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free
Software Foundation; either version 3, or (at your option) any later
version.

AET is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or
FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
for more details.

You should have received a copy of the GNU General Public License
along with GCC Exception along with this program; see the impl COPYING3.
If not see <http://www.gnu.org/licenses/>.
AET was originally developed  by the zclei@sina.com at guiyang china .
*/

#ifndef __GCC_IFACE_IMPL_H__
#define __GCC_IFACE_IMPL_H__

#include "nlib.h"


#define CLASS_IFACE_INFO_START "CLASS_IFACE_INFO_START:"
#define CLASS_IFACE_INFO_END "CLASS_IFACE_INFO_END:"
#define CLASS_IFACE_NEED_CHECK_START "CLASS_IFACE_NEED_CHECK_START:"
#define CLASS_IFACE_NEED_CHECK_END "CLASS_IFACE_NEED_CHECK_END:"

typedef struct _IfaceImpl IfaceImpl;
/* --- structures --- */
struct _IfaceImpl
{
    //需要实现aclass的接口名
    char *ifaces[30];
    int count;
};


IfaceImpl  *iface_impl_get();
char       *iface_impl_check(IfaceImpl *self);
void        iface_impl_valid(IfaceImpl *self,NPtrArray **arrays,int aLen,int needCheckPos,int infoPos);
tree        iface_impl_get_aclass_decl(IfaceImpl *self,location_t loc,ClassName *className);
void        iface_impl_add_aclass_impl(IfaceImpl *self,ClassName *className);
void        iface_imple_compile_aclass(IfaceImpl *self);

#endif


