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
 * base on alias.cc
 */

#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "backend.h"
#include "target.h"
#include "rtl.h"
#include "tree.h"
#include "gimple.h"
#include "df.h"
#include "memmodel.h"
#include "tm_p.h"
#include "gimple-ssa.h"
#include "emit-rtl.h"
#include "alias.h"
#include "fold-const.h"
#include "varasm.h"
#include "cselib.h"
#include "langhooks.h"
#include "cfganal.h"
#include "rtl-iter.h"
#include "cgraph.h"
#include "ipa-utils.h"
#include "stringpool.h"
#include "value-range.h"
#include "tree-ssanames.h"
#include "tree-dfa.h"

#include "mtcsalias.h"
#include "mtcstarget.h"
#include "mtcsprintrtl.h"
#include "aet/aetprinttree.h"

/* The aliasing API provided here solves related but different problems:

   Say there exists (in c)

   struct X {
     struct Y y1;
     struct Z z2;
   } x1, *px1,  *px2;

   struct Y y2, *py;
   struct Z z2, *pz;


   py = &x1.y1;
   px2 = &x1;

   Consider the four questions:

   Can a store to x1 interfere with px2->y1?
   Can a store to x1 interfere with px2->z2?
   Can a store to x1 change the value pointed to by with py?
   Can a store to x1 change the value pointed to by with pz?

   The answer to these questions can be yes, yes, yes, and maybe.

   The first two questions can be answered with a simple examination
   of the type system.  If structure X contains a field of type Y then
   a store through a pointer to an X can overwrite any field that is
   contained (recursively) in an X (unless we know that px1 != px2).

   The last two questions can be solved in the same way as the first
   two questions but this is too conservative.  The observation is
   that in some cases we can know which (if any) fields are addressed
   and if those addresses are used in bad ways.  This analysis may be
   language specific.  In C, arbitrary operations may be applied to
   pointers.  However, there is some indication that this may be too
   conservative for some C++ types.

   The pass ipa-type-escape does this analysis for the types whose
   instances do not escape across the compilation boundary.

   Historically in GCC, these two problems were combined and a single
   data structure that was used to represent the solution to these
   problems.  We now have two similar but different data structures,
   The data structure to solve the last two questions is similar to
   the first, but does not contain the fields whose address are never
   taken.  For types that do escape the compilation unit, the data
   structures will have identical information.
*/

/* The alias sets assigned to MEMs assist the back-end in determining
   which MEMs can alias which other MEMs.  In general, two MEMs in
   different alias sets cannot alias each other, with one important
   exception.  Consider something like:

     struct S { int i; double d; };

   a store to an `S' can alias something of either type `int' or type
   `double'.  (However, a store to an `int' cannot alias a `double'
   and vice versa.)  We indicate this via a tree structure that looks
   like:
      struct S
       /   \
      /     \
    |/_     _\|
    int    double

   (The arrows are directed and point downwards.)
    In this situation we say the alias set for `struct S' is the
   `superset' and that those for `int' and `double' are `subsets'.

   To see whether two alias sets can point to the same memory, we must
   see if either alias set is a subset of the other. We need not trace
   past immediate descendants, however, since we propagate all
   grandchildren up one level.

   Alias set zero is implicitly a superset of all other alias sets.
   However, this is no actual entry for alias set zero.  It is an
   error to attempt to explicitly construct a subset of zero.  */

struct alias_set_hash : int_hash <int, INT_MIN, INT_MIN + 1> {};

struct GTY(()) alias_set_entry {
  /* The alias set number, as stored in MEM_ALIAS_SET.  */
  alias_set_type alias_set;

  /* Nonzero if would have a child of zero: this effectively makes this
     alias set the same as alias set zero.  */
  bool has_zero_child;
  /* Nonzero if alias set corresponds to pointer type itself (i.e. not to
     aggregate contaiing pointer.
     This is used for a special case where we need an universal pointer type
     compatible with all other pointer types.  */
  bool is_pointer;
  /* Nonzero if is_pointer or if one of childs have has_pointer set.  */
  bool has_pointer;

  /* The children of the alias set.  These are not just the immediate
     children, but, in fact, all descendants.  So, if we have:

       struct T { struct S s; float f; }

     continuing our example above, the children here will be all of
     `int', `double', `float', and `struct S'.  */
  hash_map<alias_set_hash, int> *children;
};

static int compare_base_symbol_refs (MtcsAlias *self,const_rtx, const_rtx, HOST_WIDE_INT * = NULL);

/* Query statistics for the different low-level disambiguators.
   A high-level query may trigger multiple of them.  */




/* Set up all info needed to perform alias analysis on memory references.  */

/* Returns the size in bytes of the mode of X.  */
#define SIZE_FOR_MODE(X) (mtcs_mode_get_size/*!GET_MODE_SIZE*/(mtcsMode,GET_MODE (X)))

/* Cap the number of passes we make over the insns propagating alias
   information through set chains.
   ??? 10 is a completely arbitrary choice.  This should be based on the
   maximum loop depth in the CFG, but we do not have this information
   available (even if current_loops _is_ available).  */
#define MAX_ALIAS_LOOP_PASSES 10


/* Values of XINT (address, 0) of Pmode ADDRESS rtxes for special
   registers.  */
#define UNIQUE_BASE_VALUE_SP  -1
#define UNIQUE_BASE_VALUE_ARGP   -2
#define UNIQUE_BASE_VALUE_FP  -3
#define UNIQUE_BASE_VALUE_HFP -4

#define static_reg_base_value  (mtcsRTL/*this_target_rtl*/->x_static_reg_base_value)

#define REG_BASE_VALUE(X)              \
  (REGNO (X) < vec_safe_length (self->reg_base_value)       \
   ? (*self->reg_base_value)[REGNO (X)] : 0)

/* Build a decomposed reference object for querying the alias-oracle
   from the MEM rtx and store it in *REF.
   Returns false if MEM is not suitable for the alias-oracle.  */
static bool ao_ref_from_mem (MtcsAlias *self,ao_ref *ref, const_rtx mem)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);

   tree expr = mtcs_rtl_get_mem_expr/*!MEM_EXPR*/(mtcsRTL,mem);
   tree base;

   if (!expr)
      return false;

   ao_ref_init (ref, expr);

   /* Get the base of the reference and see if we have to reject or
   adjust it.  */
   base = ao_ref_base (ref);
   if (base == NULL_TREE)
      return false;

   /* The tree oracle doesn't like bases that are neither decls
   nor indirect references of SSA names.  */
   if (!(DECL_P (base)
   || (TREE_CODE (base) == MEM_REF
   && TREE_CODE (TREE_OPERAND (base, 0)) == SSA_NAME)
   || (TREE_CODE (base) == TARGET_MEM_REF
   && TREE_CODE (TMR_BASE (base)) == SSA_NAME)))
      return false;

   ref->ref_alias_set =mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem);

   /* If MEM_OFFSET or MEM_SIZE are unknown what we got from MEM_EXPR
   is conservative, so trust it.  */
   if (!mtcs_rtl_is_mem_offset_known_p/*!MEM_OFFSET_KNOWN_P*/(mtcsRTL,mem)
   || !mtcs_rtl_is_mem_size_known_p/*!MEM_SIZE_KNOWN_P*/(mtcsRTL,mem))
      return true;

   /* If MEM_OFFSET/MEM_SIZE get us outside of ref->offset/ref->max_size
   drop ref->ref.  */
   if (maybe_lt (mtcs_rtl_get_mem_offset/*!MEM_OFFSET*/(mtcsRTL,mem), 0)
   || (ref->max_size_known_p ()
   && maybe_gt ((mtcs_rtl_get_mem_offset/*!MEM_OFFSET*/(mtcsRTL,mem) +
         mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,mem)) * BITS_PER_UNIT,ref->max_size)))
      ref->ref = NULL_TREE;

   /* Refine size and offset we got from analyzing MEM_EXPR by using
   MEM_SIZE and MEM_OFFSET.  */

   ref->offset += mtcs_rtl_get_mem_offset/*!MEM_OFFSET*/(mtcsRTL,mem) * BITS_PER_UNIT;
   ref->size = mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,mem) * BITS_PER_UNIT;

   /* The MEM may extend into adjacent fields, so adjust max_size if
   necessary.  */
   if (ref->max_size_known_p ())
      ref->max_size = upper_bound (ref->max_size, ref->size);

   /* If MEM_OFFSET and MEM_SIZE might get us outside of the base object of
   the MEM_EXPR punt.  This happens for STRICT_ALIGNMENT targets a lot.  */
   if (mtcs_rtl_get_mem_expr/*!MEM_EXPR*/(mtcsRTL,mem) != mtcs_rtl_get_spill_slot_decl/*!get_spill_slot_decl*/(mtcsRTL,false)
   && (maybe_lt (ref->offset, 0)
   || (DECL_P (ref->base)
   && (DECL_SIZE (ref->base) == NULL_TREE
   || !poly_int_tree_p (DECL_SIZE (ref->base))
   || maybe_lt (wi::to_poly_offset (DECL_SIZE (ref->base)),
   ref->offset + ref->size)))))
      return false;

   return true;
}

/* Query the alias-oracle on whether the two memory rtx X and MEM may
   alias.  If TBAA_P is set also apply TBAA.  Returns true if the
   two rtxen may alias, false otherwise.  */

static bool rtx_refs_may_alias_p (MtcsAlias *self,const_rtx x, const_rtx mem, bool tbaa_p)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);

   ao_ref ref1, ref2;

   if (!ao_ref_from_mem(self,&ref1, x)
   || !ao_ref_from_mem(self,&ref2, mem))
   return true;

   return mtcs_alias_refs_may_alias_p_1/*!refs_may_alias_p_1*/(self,&ref1, &ref2,
     tbaa_p
     && mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,x) != 0
     && mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem) != 0);
}

/* Return true if the ref EARLIER behaves the same as LATER with respect
   to TBAA for every memory reference that might follow LATER.  */
//原型 refs_same_for_tbaa_p alias.h alias.cc
bool mtcs_alias_refs_same_for_tbaa_p (MtcsAlias *self,tree earlier, tree later)
{
  ao_ref earlier_ref, later_ref;
  ao_ref_init (&earlier_ref, earlier);
  ao_ref_init (&later_ref, later);
  alias_set_type earlier_set = mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,&earlier_ref);
  alias_set_type later_set = mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,&later_ref);
  if (!(earlier_set == later_set || mtcs_alias_alias_set_subset_of/*!alias_set_subset_of*/(self,later_set, earlier_set)))
    return false;
  alias_set_type later_base_set = ao_ref_base_alias_set (&later_ref);
  alias_set_type earlier_base_set = ao_ref_base_alias_set (&earlier_ref);
  return (earlier_base_set == later_base_set  || mtcs_alias_alias_set_subset_of/*!alias_set_subset_of*/(self,
        later_base_set, earlier_base_set));
}

/* Similar to refs_same_for_tbaa_p() but for use on MEM rtxs.  */
//原型 mems_same_for_tbaa_p alias.h alias.cc
bool mtcs_alias_mems_same_for_tbaa_p (MtcsAlias *self,rtx earlier, rtx later)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);

   gcc_assert (MEM_P (earlier));
   gcc_assert (MEM_P (later));

   return ((mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,earlier) == mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,later)
   || mtcs_alias_alias_set_subset_of/*!alias_set_subset_of*/(self,mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,later),
   mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,earlier)))
   && (!mtcs_rtl_get_mem_expr/*!MEM_EXPR*/(mtcsRTL,earlier)
   || mtcs_alias_refs_same_for_tbaa_p/*!refs_same_for_tbaa_p*/(self,
         mtcs_rtl_get_mem_expr/*!MEM_EXPR*/(mtcsRTL,earlier), mtcs_rtl_get_mem_expr/*!MEM_EXPR*/(mtcsRTL,later))));
}

/* Returns a pointer to the alias set entry for ALIAS_SET, if there is
   such an entry, or NULL otherwise.  */
static inline alias_set_entry * get_alias_set_entry (MtcsAlias *self,alias_set_type alias_set)
{
   return (*self->alias_sets)[alias_set];
}

/* Returns true if the alias sets for MEM1 and MEM2 are such that
   the two MEMs cannot alias each other.  */
static inline bool mems_in_disjoint_alias_sets_p (MtcsAlias *self,const_rtx mem1, const_rtx mem2)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   return (mtcsOptionsItem->x_flag_strict_aliasing
         && ! mtcs_alias_alias_sets_conflict_p/*!alias_sets_conflict_p*/(self,
               mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem1),
            mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem2)));
}

/* Return true if the first alias set is a subset of the second.  */
//原型 alias_set_subset_of alias.h alias.cc
bool mtcs_alias_alias_set_subset_of (MtcsAlias *self,alias_set_type set1, alias_set_type set2)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   alias_set_entry *ase2;

   /* Disable TBAA oracle with !flag_strict_aliasing.  */
   if (!mtcsOptionsItem->x_flag_strict_aliasing)
      return true;

   /* Everything is a subset of the "aliases everything" set.  */
   if (set2 == 0)
      return true;

   /* Check if set1 is a subset of set2.  */
   ase2 = get_alias_set_entry(self,set2);
   if (ase2 != 0 && (ase2->has_zero_child || (ase2->children && ase2->children->get (set1))))
      return true;

   /* As a special case we consider alias set of "void *" to be both subset
   and superset of every alias set of a pointer.  This extra symmetry does
   not matter for alias_sets_conflict_p but it makes aliasing_component_refs_p
   to return true on the following testcase:

   void *ptr;
   char **ptr2=(char **)&ptr;
   *ptr2 = ...

   Additionally if a set contains universal pointer, we consider every pointer
   to be a subset of it, but we do not represent this explicitely - doing so
   would require us to update transitive closure each time we introduce new
   pointer type.  This makes aliasing_component_refs_p to return true
   on the following testcase:

   struct a {void *ptr;}
   char **ptr = (char **)&a.ptr;
   ptr = ...

   This makes void * truly universal pointer type.  See pointer handling in
   get_alias_set for more details.  */
   if (ase2 && ase2->has_pointer){
      alias_set_entry *ase1 = get_alias_set_entry(self,set1);

      if (ase1 && ase1->is_pointer){
         alias_set_type voidptr_set = TYPE_ALIAS_SET (ptr_type_node);
         /* If one is ptr_type_node and other is pointer, then we consider
         them subset of each other.  */
         if (set1 == voidptr_set || set2 == voidptr_set)
            return true;
         /* If SET2 contains universal pointer's alias set, then we consdier
         every (non-universal) pointer.  */
         if (ase2->children && set1 != voidptr_set && ase2->children->get (voidptr_set))
            return true;
      }
   }
   return false;
}

/* Return true if the two specified alias sets may conflict.  */
//原型 alias_sets_conflict_p alias.h alias.cc
bool mtcs_alias_alias_sets_conflict_p (MtcsAlias *self,alias_set_type set1, alias_set_type set2)
{
   alias_set_entry *ase1;
   alias_set_entry *ase2;
   //fprintf(stderr,"mtcsalias.c mtcs_alias_alias_sets_conflict_p 00 %d %d len:%d %d\n",
        // set1,set2,self->alias_sets->length(),vec_safe_length(self->alias_sets));
   /* The easy case.  */
   if (mtcs_alias_alias_sets_must_conflict_p/*!alias_sets_must_conflict_p*/(self,set1, set2))
      return true;
   /* See if the first alias set is a subset of the second.  */
   ase1 = get_alias_set_entry(self,set1);
   if (ase1 != 0  && ase1->children && ase1->children->get (set2)){
      ++self->alias_stats.num_dag;
      return true;
   }

   /* Now do the same, but with the alias sets reversed.  */
   ase2 = get_alias_set_entry(self,set2);
   if (ase2 != 0 && ase2->children && ase2->children->get (set1)){
      ++self->alias_stats.num_dag;
      return true;
   }

   /* We want void * to be compatible with any other pointer without
   really dropping it to alias set 0. Doing so would make it
   compatible with all non-pointer types too.

   This is not strictly necessary by the C/C++ language
   standards, but avoids common type punning mistakes.  In
   addition to that, we need the existence of such universal
   pointer to implement Fortran's C_PTR type (which is defined as
   type compatible with all C pointers).  */
   if (ase1 && ase2 && ase1->has_pointer && ase2->has_pointer){
      alias_set_type voidptr_set = TYPE_ALIAS_SET (ptr_type_node);

      /* If one of the sets corresponds to universal pointer,
      we consider it to conflict with anything that is
      or contains pointer.  */
      if (set1 == voidptr_set || set2 == voidptr_set){
         ++self->alias_stats.num_universal;
         return true;
      }
      /* If one of sets is (non-universal) pointer and the other
      contains universal pointer, we also get conflict.  */
      if (ase1->is_pointer && set2 != voidptr_set && ase2->children && ase2->children->get (voidptr_set)){
         ++self->alias_stats.num_universal;
         return true;
      }
      if (ase2->is_pointer && set1 != voidptr_set && ase1->children && ase1->children->get (voidptr_set)){
         ++self->alias_stats.num_universal;
         return true;
      }
   }

   ++self->alias_stats.num_disambiguated;

   /* The two alias sets are distinct and neither one is the
   child of the other.  Therefore, they cannot conflict.  */
   return false;
}

/* Return true if the two specified alias sets will always conflict.  */
//原型 alias_sets_must_conflict_p alias.h alias.cc
bool mtcs_alias_alias_sets_must_conflict_p (MtcsAlias *self,alias_set_type set1, alias_set_type set2)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   /* Disable TBAA oracle with !flag_strict_aliasing.  */
   if (!mtcsOptionsItem->x_flag_strict_aliasing)
      return true;
   if (set1 == 0 || set2 == 0){
      ++self->alias_stats.num_alias_zero;
      return true;
   }
   if (set1 == set2){
      ++self->alias_stats.num_same_alias_set;
      return true;
   }

   return false;
}

/* Return true if any MEM object of type T1 will always conflict (using the
   dependency routines in this file) with any MEM object of type T2.
   This is used when allocating temporary storage.  If T1 and/or T2 are
   NULL_TREE, it means we know nothing about the storage.  */
//原型 objects_must_conflict_p alias.h alias.cc
bool mtcs_alias_objects_must_conflict_p (MtcsAlias *self,tree t1, tree t2)
{
   alias_set_type set1, set2;

   /* If neither has a type specified, we don't know if they'll conflict
   because we may be using them to store objects of various types, for
   example the argument and local variables areas of inlined functions.  */
   if (t1 == 0 && t2 == 0)
      return false;

   /* If they are the same type, they must conflict.  */
   if (t1 == t2){
      ++self->alias_stats.num_same_objects;
      return true;
   }
   /* Likewise if both are volatile.  */
   if (t1 != 0 && TYPE_VOLATILE (t1) && t2 != 0 && TYPE_VOLATILE (t2)){
      ++self->alias_stats.num_volatile;
      return true;
   }

   set1 = t1 ? mtcs_alias_get_alias_set/*!get_alias_set*/(self,t1) : 0;
   set2 = t2 ? mtcs_alias_get_alias_set/*!get_alias_set*/(self,t2) : 0;

   /* We can't use alias_sets_conflict_p because we must make sure
   that every subtype of t1 will conflict with every subtype of
   t2 for which a pair of subobjects of these respective subtypes
   overlaps on the stack.  */
   return mtcs_alias_alias_sets_must_conflict_p/*!alias_sets_must_conflict_p*/(self,set1, set2);
}

/* Return true if T is an end of the access path which can be used
   by type based alias oracle.  */
//原型 ends_tbaa_access_path_p alias.h alias.cc
bool mtcs_alias_ends_tbaa_access_path_p (MtcsAlias *self,const_tree t)
{
   switch (TREE_CODE (t)){
      case COMPONENT_REF:
         if (DECL_NONADDRESSABLE_P (TREE_OPERAND (t, 1)))
            return true;
         /* Permit type-punning when accessing a union, provided the access
         is directly through the union.  For example, this code does not
         permit taking the address of a union member and then storing
         through it.  Even the type-punning allowed here is a GCC
         extension, albeit a common and useful one; the C standard says
         that such accesses have implementation-defined behavior.  */
         else if (TREE_CODE (TREE_TYPE (TREE_OPERAND (t, 0))) == UNION_TYPE)
            return true;
         break;

      case ARRAY_REF:
      case ARRAY_RANGE_REF:
         if (TYPE_NONALIASED_COMPONENT (TREE_TYPE (TREE_OPERAND (t, 0))))
            return true;
         break;

      case REALPART_EXPR:
      case IMAGPART_EXPR:
         break;

      case BIT_FIELD_REF:
      case VIEW_CONVERT_EXPR:
         /* Bitfields and casts are never addressable.  */
         return true;
         break;

      default:
         gcc_unreachable ();
   }
   return false;
}

/* Return the outermost parent of component present in the chain of
   component references handled by get_inner_reference in T with the
   following property:
     - the component is non-addressable
   or NULL_TREE if no such parent exists.  In the former cases, the alias
   set of this parent is the alias set that must be used for T itself.  */
//原型 component_uses_parent_alias_set_from alias.h alias.cc
tree mtcs_alias_component_uses_parent_alias_set_from (MtcsAlias *self,const_tree t)
{
   const_tree found = NULL_TREE;
   while (handled_component_p (t)){
      if (mtcs_alias_ends_tbaa_access_path_p/*!ends_tbaa_access_path_p*/(self,t))
         found = t;
      t = TREE_OPERAND (t, 0);
   }
   if (found)
      return TREE_OPERAND (found, 0);
   return NULL_TREE;
}


/* Return whether the pointer-type T effective for aliasing may
   access everything and thus the reference has to be assigned
   alias-set zero.  */
//不移植
static bool ref_all_alias_ptr_type_p (const_tree t)
{
   return (VOID_TYPE_P (TREE_TYPE (t))  || TYPE_REF_CAN_ALIAS_ALL (t));
}

/* Return the alias set for the memory pointed to by T, which may be
   either a type or an expression.  Return -1 if there is nothing
   special about dereferencing T.  */
//不移植
static alias_set_type get_deref_alias_set_1 (tree t)
{
   /* All we care about is the type.  */
   if (! TYPE_P (t))
      t = TREE_TYPE (t);

   /* If we have an INDIRECT_REF via a void pointer, we don't
   know anything about what that might alias.  Likewise if the
   pointer is marked that way.  */
   if (ref_all_alias_ptr_type_p (t))
      return 0;

   return -1;
}

/* Return the alias set for the memory pointed to by T, which may be
   either a type or an expression.  */
//原型 get_deref_alias_set alias.h alias.cc
alias_set_type mtcs_alias_get_deref_alias_set (MtcsAlias *self,tree t)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   /* If we're not doing any alias analysis, just assume everything
   aliases everything else.  */
   if (!mtcsOptionsItem->x_flag_strict_aliasing)
      return 0;
   alias_set_type set = get_deref_alias_set_1 (t);
   /* Fall back to the alias-set of the pointed-to type.  */
   if (set == -1){
      if (! TYPE_P (t))
         t = TREE_TYPE (t);
      set = mtcs_alias_get_alias_set/*!get_alias_set*/(self,TREE_TYPE (t));
   }
   return set;
}

/* Return the pointer-type relevant for TBAA purposes from the
   memory reference tree *T or NULL_TREE in which case *T is
   adjusted to point to the outermost component reference that
   can be used for assigning an alias set.  */
//原型 reference_alias_ptr_type_1 alias.h alias.cc
tree mtcs_alias_reference_alias_ptr_type_1 (MtcsAlias *self,tree *t)
{
   tree inner;

   /* Get the base object of the reference.  */
   inner = *t;
   while (handled_component_p (inner)){
      /* If there is a VIEW_CONVERT_EXPR in the chain we cannot use
      the type of any component references that wrap it to
      determine the alias-set.  */
      if (TREE_CODE (inner) == VIEW_CONVERT_EXPR)
         *t = TREE_OPERAND (inner, 0);
      inner = TREE_OPERAND (inner, 0);
   }

   /* Handle pointer dereferences here, they can override the
   alias-set.  */
   if (INDIRECT_REF_P (inner)
   && ref_all_alias_ptr_type_p (TREE_TYPE (TREE_OPERAND (inner, 0))))
      return TREE_TYPE (TREE_OPERAND (inner, 0));
   else if (TREE_CODE (inner) == TARGET_MEM_REF)
      return TREE_TYPE (TMR_OFFSET (inner));
   else if (TREE_CODE (inner) == MEM_REF
   && ref_all_alias_ptr_type_p (TREE_TYPE (TREE_OPERAND (inner, 1))))
      return TREE_TYPE (TREE_OPERAND (inner, 1));

   /* If the innermost reference is a MEM_REF that has a
   conversion embedded treat it like a VIEW_CONVERT_EXPR above,
   using the memory access type for determining the alias-set.  */
   if (TREE_CODE (inner) == MEM_REF && (TYPE_MAIN_VARIANT (TREE_TYPE (inner))
         != TYPE_MAIN_VARIANT (TREE_TYPE (TREE_TYPE (TREE_OPERAND (inner, 1)))))){
      tree alias_ptrtype = TREE_TYPE (TREE_OPERAND (inner, 1));
      /* Unless we have the (aggregate) effective type of the access
      somewhere on the access path.  If we have for example
      (&a->elts[i])->l.len exposed by abstraction we'd see
      MEM <A> [(B *)a].elts[i].l.len and we can use the alias set
      of 'len' when typeof (MEM <A> [(B *)a].elts[i]) == B for
      example.  See PR111715.  */
      tree inner = *t;
      while (handled_component_p (inner)
      && (TYPE_MAIN_VARIANT (TREE_TYPE (inner)) != TYPE_MAIN_VARIANT (TREE_TYPE (alias_ptrtype))))
         inner = TREE_OPERAND (inner, 0);
      if (TREE_CODE (inner) == MEM_REF)
         return alias_ptrtype;
   }

   /* Otherwise, pick up the outermost object that we could have
   a pointer to.  */
   tree tem = mtcs_alias_component_uses_parent_alias_set_from/*!component_uses_parent_alias_set_from*/(self,*t);
   if (tem)
      *t = tem;

   return NULL_TREE;
}

/* Return the pointer-type relevant for TBAA purposes from the
   gimple memory reference tree T.  This is the type to be used for
   the offset operand of MEM_REF or TARGET_MEM_REF replacements of T
   and guarantees that get_alias_set will return the same alias
   set for T and the replacement.  */
//原型 reference_alias_ptr_type alias.h alias.cc
tree mtcs_alias_reference_alias_ptr_type (MtcsAlias *self,tree t)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsTree  *mtcsTree=mtcs_target_get_tree(mtcsTarget);
   MtcsLang *mtcsLang=mtcs_target_get_lang(mtcsTarget);

   /* If the frontend assigns this alias-set zero, preserve that.  */
   if (mtcsLang/*!lang_hooks.get_alias_set*/->hook.get_alias_set(mtcsLang,t) == 0){
      printf("mtcs_alias_reference_alias_ptr_type 00 %s %p\n",get_tree_code_name(TREE_CODE(t)),t);
      return ptr_type_node;
   }

   tree ptype = mtcs_alias_reference_alias_ptr_type_1/*!reference_alias_ptr_type_1*/(self,&t);
   /* If there is a given pointer type for aliasing purposes, return it.  */
   if (ptype != NULL_TREE)
      return ptype;

   /* Otherwise build one from the outermost component reference we
   may use.  */
   if (TREE_CODE (t) == MEM_REF
   || TREE_CODE (t) == TARGET_MEM_REF)
      return TREE_TYPE (TREE_OPERAND (t, 1));
   else
      return mtcs_tree_build_pointer_type/*!build_pointer_type*/(mtcsTree,TYPE_MAIN_VARIANT (TREE_TYPE (t)));
}

/* Return whether the pointer-types T1 and T2 used to determine
   two alias sets of two references will yield the same answer
   from get_deref_alias_set.  */
//原型 alias_ptr_types_compatible_p alias.h alias.cc
bool mtcs_alias_alias_ptr_types_compatible_p (MtcsAlias *self,tree t1, tree t2)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   if (TYPE_MAIN_VARIANT (t1) == TYPE_MAIN_VARIANT (t2))
      return true;

   if (ref_all_alias_ptr_type_p (t1) || ref_all_alias_ptr_type_p (t2))
      return false;

   /* This function originally abstracts from simply comparing
   get_deref_alias_set so that we are sure this still computes
   the same result after LTO type merging is applied.
   When in LTO type merging is done we can actually do this compare.
   */
   if (mtcsOptionsItem->x_in_lto_p)
      return mtcs_alias_get_deref_alias_set/*!get_deref_alias_set*/(self,t1)
            == mtcs_alias_get_deref_alias_set/*!get_deref_alias_set*/(self,t2);
   else
      return (TYPE_MAIN_VARIANT (TREE_TYPE (t1))  == TYPE_MAIN_VARIANT (TREE_TYPE (t2)));
}

/* Create emptry alias set entry.  */
//原型 init_alias_set_entry alias.h alias.cc
alias_set_entry * mtcs_alias_init_alias_set_entry (MtcsAlias *self,alias_set_type set)
{
   alias_set_entry *ase = ggc_alloc<alias_set_entry> ();
   ase->alias_set = set;
   ase->children = NULL;
   ase->has_zero_child = false;
   ase->is_pointer = false;
   ase->has_pointer = false;
   gcc_checking_assert (!get_alias_set_entry(self,set));
   (*self->alias_sets)[set] = ase;
   return ase;
}

/* Return the alias set for T, which may be either a type or an
   expression.  Call language-specific routine for help, if needed.  */
//原型 get_alias_set alias.h alias.cc
alias_set_type mtcs_alias_get_alias_set (MtcsAlias *self,tree t)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsTree *mtcsTree=mtcs_target_get_tree(mtcsTarget);
   MtcsLang *mtcsLang=mtcs_target_get_lang(mtcsTarget);
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsAsm *mtcsAsm=mtcs_target_get_asm(mtcsTarget);
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;
   //MtcsIpaDevirt *mtcsIpaDevirt=(MtcsIpaDevirt *)mtcs_target_get_pass(mtcsTarget,IPA_PASS,"devirt");

   alias_set_type set;

   /* We cannot give up with -fno-strict-aliasing because we need to build
   proper type representations for possible functions which are built with
   -fstrict-aliasing.  */

   /* return 0 if this or its type is an error.  */
   if (t == error_mark_node || (! TYPE_P (t)
   && (TREE_TYPE (t) == 0 || TREE_TYPE (t) == error_mark_node)))
      return 0;

   /* We can be passed either an expression or a type.  This and the
   language-specific routine may make mutually-recursive calls to each other
   to figure out what to do.  At each juncture, we see if this is a tree
   that the language may need to handle specially.  First handle things that
   aren't types.  */
   if (! TYPE_P (t)){
      /* Give the language a chance to do something with this tree
      before we look at it.  */
      STRIP_NOPS (t);
      set = mtcsLang/*!lang_hooks.get_alias_set*/->hook.get_alias_set(mtcsLang,t);
      if (set != -1)
         return set;

      /* Get the alias pointer-type to use or the outermost object
      that we could have a pointer to.  */
      tree ptype = mtcs_alias_reference_alias_ptr_type_1/*!reference_alias_ptr_type_1*/(self,&t);
      if (ptype != NULL)
         return mtcs_alias_get_deref_alias_set/*!get_deref_alias_set*/(self,ptype);

      /* If we've already determined the alias set for a decl, just return
      it.  This is necessary for C++ anonymous unions, whose component
      variables don't look like union members (boo!).  */
      if (VAR_P (t)  && DECL_RTL_SET_P (t) && MEM_P (mtcs_asm_decl_rtl/*!DECL_RTL*/(mtcsAsm,t))){
         return mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mtcs_asm_decl_rtl/*!DECL_RTL*/(mtcsAsm,t));
      }
      /* Now all we care about is the type.  */
      t = TREE_TYPE (t);
   }

   /* Variant qualifiers don't affect the alias set, so get the main
   variant.  */
   t = TYPE_MAIN_VARIANT (t);

   if (AGGREGATE_TYPE_P (t) && TYPE_TYPELESS_STORAGE (t))
      return 0;

   /* Always use the canonical type as well.  If this is a type that
   requires structural comparisons to identify compatible types
   use alias set zero.  */
   if (TYPE_STRUCTURAL_EQUALITY_P (t)){
      /* Allow the language to specify another alias set for this
      type.  */
      set = mtcsLang/*!lang_hooks.get_alias_set*/->hook.get_alias_set(mtcsLang,t);
      if (set != -1)
         return set;
      /* Handle structure type equality for pointer types, arrays and vectors.
      This is easy to do, because the code below ignores canonical types on
      these anyway.  This is important for LTO, where TYPE_CANONICAL for
      pointers cannot be meaningfully computed by the frontend.  */
      if (canonical_type_used_p (t)){
         /* In LTO we set canonical types for all types where it makes
         sense to do so.  Double check we did not miss some type.  */
         gcc_checking_assert (!mtcsOptionsItem->x_in_lto_p || !type_with_alias_set_p (t));
         return 0;
      }
   }else{
      //printf("mtcs_alias_get_alias_set 11 %p %d %d\n",t,TYPE_ALIAS_SET (t),TYPE_ALIAS_SET (TYPE_CANONICAL (t)));
      t = TYPE_CANONICAL (t);
      gcc_checking_assert (!TYPE_STRUCTURAL_EQUALITY_P (t));
   }

   /* If this is a type with a known alias set, return it.  */
   gcc_checking_assert (t == TYPE_MAIN_VARIANT (t));
   if (TYPE_ALIAS_SET_KNOWN_P (t)){
     // printf("mtcs_alias_get_alias_set 22 %p %d\n",t,TYPE_ALIAS_SET (t));
      return TYPE_ALIAS_SET (t);
   }

   /* We don't want to set TYPE_ALIAS_SET for incomplete types.  */
   if (!COMPLETE_TYPE_P (t)){
      /* For arrays with unknown size the conservative answer is the
      alias set of the element type.  */
      if (TREE_CODE (t) == ARRAY_TYPE)
         return mtcs_alias_get_alias_set/*!get_alias_set*/(self,TREE_TYPE (t));

      /* But return zero as a conservative answer for incomplete types.  */
      return 0;
   }

   /* See if the language has special handling for this type.  */
   set =  mtcsLang/*!lang_hooks.get_alias_set*/->hook.get_alias_set(mtcsLang,t);
   //printf("mtcs_alias_get_alias_set 33 %p %d\n",t,set);

   if (set != -1)
      return set;
   /* There are no objects of FUNCTION_TYPE, so there's no point in
   using up an alias set for them.  (There are, of course, pointers
   and references to functions, but that's different.)  */
   else if (TREE_CODE (t) == FUNCTION_TYPE || TREE_CODE (t) == METHOD_TYPE)
      set = 0;

   /* Unless the language specifies otherwise, let vector types alias
   their components.  This avoids some nasty type punning issues in
   normal usage.  And indeed lets vectors be treated more like an
   array slice.  */
   else if (TREE_CODE (t) == VECTOR_TYPE)
      set = mtcs_alias_get_alias_set/*!get_alias_set*/(self,TREE_TYPE (t));

   /* Unless the language specifies otherwise, treat array types the
   same as their components.  This avoids the asymmetry we get
   through recording the components.  Consider accessing a
   character(kind=1) through a reference to a character(kind=1)[1:1].
   Or consider if we want to assign integer(kind=4)[0:D.1387] and
   integer(kind=4)[4] the same alias set or not.
   Just be pragmatic here and make sure the array and its element
   type get the same alias set assigned.  */
   else if (TREE_CODE (t) == ARRAY_TYPE  && (!TYPE_NONALIASED_COMPONENT (t) || TYPE_STRUCTURAL_EQUALITY_P (t)))
      set = mtcs_alias_get_alias_set/*!get_alias_set*/(self,TREE_TYPE (t));

   /* From the former common C and C++ langhook implementation:

   Unfortunately, there is no canonical form of a pointer type.
   In particular, if we have `typedef int I', then `int *', and
   `I *' are different types.  So, we have to pick a canonical
   representative.  We do this below.

   Technically, this approach is actually more conservative that
   it needs to be.  In particular, `const int *' and `int *'
   should be in different alias sets, according to the C and C++
   standard, since their types are not the same, and so,
   technically, an `int **' and `const int **' cannot point at
   the same thing.

   But, the standard is wrong.  In particular, this code is
   legal C++:

   int *ip;
   int **ipp = &ip;
   const int* const* cipp = ipp;
   And, it doesn't make sense for that to be legal unless you
   can dereference IPP and CIPP.  So, we ignore cv-qualifiers on
   the pointed-to types.  This issue has been reported to the
   C++ committee.

   For this reason go to canonical type of the unqalified pointer type.
   Until GCC 6 this code set all pointers sets to have alias set of
   ptr_type_node but that is a bad idea, because it prevents disabiguations
   in between pointers.  For Firefox this accounts about 20% of all
   disambiguations in the program.  */
   else if (POINTER_TYPE_P (t) && t != ptr_type_node){
      tree p;
      auto_vec <bool, 8> reference;

      /* Unnest all pointers and references.
      We also want to make pointer to array/vector equivalent to pointer to
      its element (see the reasoning above). Skip all those types, too.  */
      for (p = t; POINTER_TYPE_P (p)
      || (TREE_CODE (p) == ARRAY_TYPE
      && (!TYPE_NONALIASED_COMPONENT (p)
      || !COMPLETE_TYPE_P (p)
      || TYPE_STRUCTURAL_EQUALITY_P (p)))
      || TREE_CODE (p) == VECTOR_TYPE;
         p = TREE_TYPE (p)){
      /* Ada supports recursive pointers.  Instead of doing recursion
      check, just give up once the preallocated space of 8 elements
      is up.  In this case just punt to void * alias set.  */
      if (reference.length () == 8){
         p = ptr_type_node;
         break;
      }
      if (TREE_CODE (p) == REFERENCE_TYPE)
         /* In LTO we want languages that use references to be compatible
         with languages that use pointers.  */
         reference.safe_push (true && !in_lto_p);
         if (TREE_CODE (p) == POINTER_TYPE)
            reference.safe_push (false);
      }
      p = TYPE_MAIN_VARIANT (p);

      /* In LTO for C++ programs we can turn incomplete types to complete
      using ODR name lookup.  */
      if (in_lto_p && TYPE_STRUCTURAL_EQUALITY_P (p) && odr_type_p (p)){
         //应该不会进入这里，因为mtcs不需要in_lto_p,所以需要mtcs_ipa_devirt_prevailing_odr_type
         //恢复原来的 prevailing_odr_type
         //p = mtcs_ipa_devirt_prevailing_odr_type/*!prevailing_odr_type*/(mtcsIpaDevirt,p);
         n_error("不应该进入这里。mtcs_alias_get_alias_set\n");
         p = prevailing_odr_type(p);
         gcc_checking_assert (TYPE_MAIN_VARIANT (p) == p);
      }

      /* Make void * compatible with char * and also void **.
      Programs are commonly violating TBAA by this.

      We also make void * to conflict with every pointer
      (see record_component_aliases) and thus it is safe it to use it for
      pointers to types with TYPE_STRUCTURAL_EQUALITY_P.  */
      if (TREE_CODE (p) == VOID_TYPE || TYPE_STRUCTURAL_EQUALITY_P (p))
         set = mtcs_alias_get_alias_set/*!get_alias_set*/(self,ptr_type_node);
      else{
         /* Rebuild pointer type starting from canonical types using
         unqualified pointers and references only.  This way all such
         pointers will have the same alias set and will conflict with
         each other.

         Most of time we already have pointers or references of a given type.
         If not we build new one just to be sure that if someone later
         (probably only middle-end can, as we should assign all alias
         classes only after finishing translation unit) builds the pointer
         type, the canonical type will match.  */
         p = TYPE_CANONICAL (p);
         while (!reference.is_empty ()){
            if (reference.pop ())
               p =mtcs_tree_build_reference_type/*!build_reference_type*/(mtcsTree,p);
            else
               p =mtcs_tree_build_pointer_type/*!build_pointer_type*/(mtcsTree,p);
            gcc_checking_assert (p == TYPE_MAIN_VARIANT (p));
            /* build_pointer_type should always return the canonical type.
            For LTO TYPE_CANOINCAL may be NULL, because we do not compute
            them.  Be sure that frontends do not glob canonical types of
            pointers in unexpected way and that p == TYPE_CANONICAL (p)
            in all other cases.  */
            gcc_checking_assert (!TYPE_CANONICAL (p) || p == TYPE_CANONICAL (p));
         }

         /* Assign the alias set to both p and t.
         We cannot call get_alias_set (p) here as that would trigger
         infinite recursion when p == t.  In other cases it would just
         trigger unnecesary legwork of rebuilding the pointer again.  */
         gcc_checking_assert (p == TYPE_MAIN_VARIANT (p));
         if (TYPE_ALIAS_SET_KNOWN_P (p)){
            set = TYPE_ALIAS_SET (p);
            //printf("mtcs_alias_get_alias_set ww--- %p %d\n",p,set);
         }else{
            set = mtcs_alias_new_alias_set/*!new_alias_set*/(self);
            //printf("mtcs_alias_get_alias_set vv--- %p %d\n",p,set);
            TYPE_ALIAS_SET (p) = set;
         }
      }
   }
   /* Alias set of ptr_type_node is special and serve as universal pointer which
   is TBAA compatible with every other pointer type.  Be sure we have the
   alias set built even for LTO which otherwise keeps all TYPE_CANONICAL
   of pointer types NULL.  */
   else if (t == ptr_type_node)
      set = mtcs_alias_new_alias_set/*!new_alias_set*/(self);

   /* Otherwise make a new alias set for this type.  */
   else{
      /* Each canonical type gets its own alias set, so canonical types
      shouldn't form a tree.  It doesn't really matter for types
      we handle specially above, so only check it where it possibly
      would result in a bogus alias set.  */
      gcc_checking_assert (TYPE_CANONICAL (t) == t);

      set = mtcs_alias_new_alias_set/*!new_alias_set*/(self);
   }
   //printf("mtcs_alias_get_alias_set 44 %p %d\n",t,set);

   TYPE_ALIAS_SET (t) = set;

   /* If this is an aggregate type or a complex type, we must record any
   component aliasing information.  */
   if (AGGREGATE_TYPE_P (t) || TREE_CODE (t) == COMPLEX_TYPE){
      //printf("mtcs_alias_get_alias_set 44aa %p %d\n",t,set);
      mtcs_alias_record_component_aliases/*!record_component_aliases*/(self,t);
   }
   /* We treat pointer types specially in alias_set_subset_of.  */
   if (POINTER_TYPE_P (t) && set){
      alias_set_entry *ase = get_alias_set_entry(self,set);
      //printf("mtcs_alias_get_alias_set 55 %p %d ase:%p\n",t,set,ase);
      if (!ase)
         ase = mtcs_alias_init_alias_set_entry/*!init_alias_set_entry*/(self,set);
      ase->is_pointer = true;
      ase->has_pointer = true;
   }

   return set;
}

/* Return a brand-new alias set.  */
//原型 new_alias_set alias.h alias.cc
alias_set_type mtcs_alias_new_alias_set (MtcsAlias *self)
{
   //fprintf(stderr,"mtcsalias.c mtcs_alias_new_alias_set 00-- %p\n",self->alias_sets);
   if (self->alias_sets == 0){
      //fprintf(stderr,"mtcsalias.c mtcs_alias_new_alias_set 11-- %p\n",self->alias_sets);
      vec_safe_push (self->alias_sets, (alias_set_entry *) NULL);
   }
   vec_safe_push (self->alias_sets, (alias_set_entry *) NULL);
   //fprintf(stderr,"mtcsalias.c mtcs_alias_new_alias_set 22-- %d\n",self->alias_sets->length ());
   return self->alias_sets->length () - 1;
}

/* Indicate that things in SUBSET can alias things in SUPERSET, but that
   not everything that aliases SUPERSET also aliases SUBSET.  For example,
   in C, a store to an `int' can alias a load of a structure containing an
   `int', and vice versa.  But it can't alias a load of a 'double' member
   of the same structure.  Here, the structure would be the SUPERSET and
   `int' the SUBSET.  This relationship is also described in the comment at
   the beginning of this file.

   This function should be called only once per SUPERSET/SUBSET pair.

   It is illegal for SUPERSET to be zero; everything is implicitly a
   subset of alias set zero.  */
//原型 record_alias_subset alias.h alias.cc
void mtcs_alias_record_alias_subset (MtcsAlias *self,alias_set_type superset, alias_set_type subset)
{
   alias_set_entry *superset_entry;
   alias_set_entry *subset_entry;

   /* It is possible in complex type situations for both sets to be the same,
   in which case we can ignore this operation.  */
   if (superset == subset)
      return;

   gcc_assert (superset);

   superset_entry = get_alias_set_entry(self,superset);
   if (superset_entry == 0){
      /* Create an entry for the SUPERSET, so that we have a place to
      attach the SUBSET.  */
      superset_entry = mtcs_alias_init_alias_set_entry/*!init_alias_set_entry*/(self,superset);
   }

   if (subset == 0)
      superset_entry->has_zero_child = 1;
   else{
      if (!superset_entry->children)
         superset_entry->children  = hash_map<alias_set_hash, int>::create_ggc (64);

      /* Enter the SUBSET itself as a child of the SUPERSET.  If it was
      already there we're done.  */
      if (superset_entry->children->put (subset, 0))
         return;

      subset_entry = get_alias_set_entry(self,subset);
      /* If there is an entry for the subset, enter all of its children
      (if they are not already present) as children of the SUPERSET.  */
      if (subset_entry){
         if (subset_entry->has_zero_child)
            superset_entry->has_zero_child = true;
         if (subset_entry->has_pointer)
            superset_entry->has_pointer = true;

         if (subset_entry->children){
            hash_map<alias_set_hash, int>::iterator iter  = subset_entry->children->begin ();
            for (; iter != subset_entry->children->end (); ++iter)
               superset_entry->children->put ((*iter).first, (*iter).second);
         }
      }
   }
}

/* Record that component types of TYPE, if any, are part of SUPERSET for
   aliasing purposes.  For record types, we only record component types
   for fields that are not marked non-addressable.  For array types, we
   only record the component type if it is not marked non-aliased.  */
static void record_component_aliases_1 (MtcsAlias *self,tree type, alias_set_type superset)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   tree field;

   if (superset == 0)
      return;

   switch (TREE_CODE (type)){
      case RECORD_TYPE:
      case UNION_TYPE:
      case QUAL_UNION_TYPE:
      {
      /* LTO non-ODR type merging does not make any difference between
      component pointer types.  We may have

      struct foo {int *a;};

      as TYPE_CANONICAL of

      struct bar {float *a;};

      Because accesses to int * and float * do not alias, we would get
      false negative when accessing the same memory location by
      float ** and bar *. We thus record the canonical type as:

      struct {void *a;};

      void * is special cased and works as a universal pointer type.
      Accesses to it conflicts with accesses to any other pointer
      type.  */
      bool void_pointers = mtcsOptionsItem->x_in_lto_p  && (!odr_type_p (type) || !odr_based_tbaa_p (type));
      int cc=0;
      for (field = TYPE_FIELDS (type); field != 0; field = DECL_CHAIN (field))
         if (TREE_CODE (field) == FIELD_DECL && !DECL_NONADDRESSABLE_P (field)){
            tree t = TREE_TYPE (field);
            if (void_pointers){
               /* VECTOR_TYPE and ARRAY_TYPE share the alias set with their
               element type and that type has to be normalized to void *,
               too, in the case it is a pointer. */
               while (!canonical_type_used_p (t) && !POINTER_TYPE_P (t)){
                  gcc_checking_assert (TYPE_STRUCTURAL_EQUALITY_P (t));
                  t = TREE_TYPE (t);
               }
               if (POINTER_TYPE_P (t))
                  t = ptr_type_node;
               else if (mtcsOptionsItem->x_flag_checking)
                  gcc_checking_assert (mtcs_alias_get_alias_set/*!get_alias_set*/(self,t)
                        == mtcs_alias_get_alias_set/*!get_alias_set*/(self,TREE_TYPE (field)));
            }
            //printf("record_component_aliases_1 cc:%d record:%p field:%p field type:%p\n",cc++,type,field,t);
            alias_set_type set = mtcs_alias_get_alias_set/*!get_alias_set*/(self,t);
            mtcs_alias_record_alias_subset/*!record_alias_subset*/(self,superset, set);
            /* If the field has alias-set zero make sure to still record
            any componets of it.  This makes sure that for
            struct A {
            struct B {
            int i;
            char c[4];
            } b;
            };
            in C++ even though 'B' has alias-set zero because
            TYPE_TYPELESS_STORAGE is set, 'A' has the alias-set of
            'int' as subset.  */
            if (set == 0)
               record_component_aliases_1(self,t, superset);
         }
      }
         break;

      case COMPLEX_TYPE:
         mtcs_alias_record_alias_subset/*!record_alias_subset*/(self,
               superset, mtcs_alias_get_alias_set/*!get_alias_set*/(self,TREE_TYPE (type)));
         break;

      /* VECTOR_TYPE and ARRAY_TYPE share the alias set with their
      element type.  */

      default:
         break;
   }
}

/* Record that component types of TYPE, if any, are part of that type for
   aliasing purposes.  For record types, we only record component types
   for fields that are not marked non-addressable.  For array types, we
   only record the component type if it is not marked non-aliased.  */
//原型 record_component_aliases alias.h alias.cc
void mtcs_alias_record_component_aliases (MtcsAlias *self,tree type)
{
   alias_set_type superset = mtcs_alias_get_alias_set/*!get_alias_set*/(self,type);
   record_component_aliases_1 (self,type, superset);
}

//原型 get_varargs_alias_set alias.h alias.cc
alias_set_type mtcs_alias_get_varargs_alias_set (MtcsAlias *self)
{
#if 1
  /* We now lower VA_ARG_EXPR, and there's currently no way to attach the
     varargs alias set to an INDIRECT_REF (FIXME!), so we can't
     consistently use the varargs alias set for loads from the varargs
     area.  So don't use it anywhere.  */
  return 0;
#else
  if (self->varargs_set == -1)
    self->varargs_set = mtcs_alias_new_alias_set/*!new_alias_set*/(self);

  return self->varargs_set;
#endif
}


//原型 get_frame_alias_set alias.h alias.cc
alias_set_type mtcs_alias_get_frame_alias_set (MtcsAlias *self)
{
  if (self->frame_set == -1)
    self->frame_set = mtcs_alias_new_alias_set/*!new_alias_set*/(self);

  return self->frame_set;
}

/* Create a new, unique base with id ID.  */
static rtx unique_base_value (MtcsAlias *self,HOST_WIDE_INT id)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   return gen_rtx_ADDRESS (mtcs_mode_get_Pmode(mtcsMode), id);
}

/* Return true if accesses based on any other base value cannot alias
   those based on X.  */

static bool unique_base_value_p (MtcsAlias *self,rtx x)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   return GET_CODE (x) == ADDRESS && GET_MODE (x) == mtcs_mode_get_Pmode(mtcsMode);
}

/* Inside SRC, the source of a SET, find a base address.  */

static rtx find_base_value (MtcsAlias *self,rtx src)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);
   MtcsExplow *mtcsExplow=mtcs_target_get_explow(mtcsTarget);

   unsigned int regno;
   scalar_int_mode int_mode;
   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);
   //#if defined (FIND_BASE_TERM) host=1 nvptx=0
   //  /* Try machine-dependent ways to find the base term.  */
   //  src = FIND_BASE_TERM (src);
   //#endif

   switch (GET_CODE (src)){
      case SYMBOL_REF:
      case LABEL_REF:
         return src;

      case REG:
         regno = REGNO (src);
         /* At the start of a function, argument registers have known base
         values which may be lost later.  Returning an ADDRESS
         expression here allows optimization based on argument values
         even when the argument registers are used for other purposes.  */
         if (regno < firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/ && self->copying_arguments)
            return self->new_reg_base_value[regno];

         /* If a pseudo has a known base value, return it.  Do not do this
         for non-fixed hard regs since it can result in a circular
         dependency chain for registers which have values at function entry.

         The test above is not sufficient because the scheduler may move
         a copy out of an arg reg past the NOTE_INSN_FUNCTION_BEGIN.  */
         if ((regno >= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/
               || mtcsReg->hardRegs.x_fixed_regs/*!fixed_regs*/[regno])
               && regno < vec_safe_length (self->reg_base_value)){
            /* If we're inside init_alias_analysis, use new_reg_base_value
            to reduce the number of relaxation iterations.  */
            if (self->new_reg_base_value && self->new_reg_base_value[regno] && DF_REG_DEF_COUNT (regno) == 1)
               return self->new_reg_base_value[regno];

            if ((*self->reg_base_value)[regno])
               return (*self->reg_base_value)[regno];
         }

         return 0;

      case MEM:
         /* Check for an argument passed in memory.  Only record in the
         copying-arguments block; it is too hard to track changes
         otherwise.  */
         if (self->copying_arguments
         && (XEXP (src, 0) ==mtcs_rtl_get_arg_pointer_rtx/*!arg_pointer_rtx*/(mtcsRTL)
         || (GET_CODE (XEXP (src, 0)) == PLUS
         && XEXP (XEXP (src, 0), 0) == mtcs_rtl_get_arg_pointer_rtx/*!arg_pointer_rtx*/(mtcsRTL))))
            return self->arg_base_value;
         return 0;

      case CONST:
         src = XEXP (src, 0);
         if (GET_CODE (src) != PLUS && GET_CODE (src) != MINUS)
            break;

      /* fall through */

      case PLUS:
      case MINUS:
      {
         rtx src_0 = XEXP (src, 0), src_1 = XEXP (src, 1);

         /* If either operand is a CONST_INT, then the other is the base.  */
         if (CONST_INT_P (src_1))
            return find_base_value(self,src_0);
         else if (CONST_INT_P (src_0))
            return find_base_value(self,src_1);

         return 0;
      }

      case LO_SUM:
         /* The standard form is (lo_sum reg sym) so look only at the
         second operand.  */
         return find_base_value(self,XEXP (src, 1));

      case AND:
         /* Look through aligning ANDs.  And AND with zero or one with
         the LSB set isn't one (see for example PR92462).  */
         if (CONST_INT_P (XEXP (src, 1))
         && INTVAL (XEXP (src, 1)) != 0
         && (INTVAL (XEXP (src, 1)) & 1) == 0)
            return find_base_value(self,XEXP (src, 0));
         return 0;

      case TRUNCATE:
         /* As we do not know which address space the pointer is referring to, we can
         handle this only if the target does not support different pointer or
         address modes depending on the address space.  */
         if (!mtcs_target_target_default_pointer_address_modes_p/*!target_default_pointer_address_modes_p*/(mtcsTarget))
            break;
         if (!mtcs_mode_is_a <scalar_int_mode>(mtcsMode,GET_MODE (src), &int_mode)
         || mtcs_mode_get_precision/*!GET_MODE_PRECISION*/(mtcsMode,int_mode)
         < mtcs_mode_get_precision/*!GET_MODE_PRECISION*/(mtcsMode,mtcs_mode_get_Pmode(mtcsMode)))
         break;
      /* Fall through.  */
      case HIGH:
      case PRE_INC:
      case PRE_DEC:
      case POST_INC:
      case POST_DEC:
      case PRE_MODIFY:
      case POST_MODIFY:
         return find_base_value(self,XEXP (src, 0));

      case ZERO_EXTEND:
      case SIGN_EXTEND:   /* used for NT/Alpha pointers */
         /* As we do not know which address space the pointer is referring to, we can
         handle this only if the target does not support different pointer or
         address modes depending on the address space.  */
         if (!mtcs_target_target_default_pointer_address_modes_p/*!target_default_pointer_address_modes_p*/(mtcsTarget))
            break;

         {
            rtx temp = find_base_value(self,XEXP (src, 0));

            if (temp != 0 && CONSTANT_P (temp))
               temp = mtcs_explow_convert_memory_address/*!convert_memory_address*/(mtcsExplow,mtcs_mode_get_Pmode(mtcsMode), temp);

            return temp;
         }

      default:
         break;
   }

   return 0;
}


static void record_set (MtcsAlias *self,rtx dest, const_rtx set, void *data ATTRIBUTE_UNUSED)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);

   unsigned regno;
   rtx src;
   int n;

   if (!REG_P (dest))
      return;

   regno = REGNO (dest);

   gcc_checking_assert (regno < self->reg_base_value->length ());

   n = REG_NREGS (dest);
   if (n != 1){
      while (--n >= 0){
         bitmap_set_bit (self->reg_seen, regno + n);
         self->new_reg_base_value[regno + n] = 0;
      }
      return;
   }

   if (set){
      /* A CLOBBER wipes out any old value but does not prevent a previously
      unset register from acquiring a base address (i.e. reg_seen is not
      set).  */
      if (GET_CODE (set) == CLOBBER){
         self->new_reg_base_value[regno] = 0;
         return;
      }

      src = SET_SRC (set);
   }else{
      /* There's a REG_NOALIAS note against DEST.  */
      if (bitmap_bit_p (self->reg_seen, regno)){
         self->new_reg_base_value[regno] = 0;
         return;
      }
      bitmap_set_bit (self->reg_seen, regno);
      self->new_reg_base_value[regno] = unique_base_value(self,self->unique_id++);
      return;
   }

   /* If this is not the first set of REGNO, see whether the new value
   is related to the old one.  There are two cases of interest:

   (1) The register might be assigned an entirely new value
   that has the same base term as the original set.

   (2) The set might be a simple self-modification that
   cannot change REGNO's base value.

   If neither case holds, reject the original base value as invalid.
   Note that the following situation is not detected:

   extern int x, y;  int *p = &x; p += (&y-&x);

   ANSI C does not allow computing the difference of addresses
   of distinct top level objects.  */
   if (self->new_reg_base_value[regno] != 0 && find_base_value(self,src) != self->new_reg_base_value[regno])
      switch (GET_CODE (src)){
         case LO_SUM:
         case MINUS:
            if (XEXP (src, 0) != dest && XEXP (src, 1) != dest)
               self->new_reg_base_value[regno] = 0;
            break;
         case PLUS:
         /* If the value we add in the PLUS is also a valid base value,
         this might be the actual base value, and the original value
         an index.  */
         {
            rtx other = NULL_RTX;

            if (XEXP (src, 0) == dest)
               other = XEXP (src, 1);
            else if (XEXP (src, 1) == dest)
               other = XEXP (src, 0);

            if (! other || find_base_value(self,other))
               self->new_reg_base_value[regno] = 0;
            break;
         }
         case AND:
            if (XEXP (src, 0) != dest || !CONST_INT_P (XEXP (src, 1)))
               self->new_reg_base_value[regno] = 0;
            break;
         default:
            self->new_reg_base_value[regno] = 0;
            break;
      }
   /* If this is the first set of a register, record the value.  */
   else if ((regno >= mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg)
         || ! mtcsReg->hardRegs.x_fixed_regs/*!fixed_regs*/[regno])
   && ! bitmap_bit_p (self->reg_seen, regno) && self->new_reg_base_value[regno] == 0)
      self->new_reg_base_value[regno] = find_base_value(self,src);

   bitmap_set_bit (self->reg_seen, regno);
}

/* Return REG_BASE_VALUE for REGNO.  Selective scheduler uses this to avoid
   using hard registers with non-null REG_BASE_VALUE for renaming.  */
//原型 get_reg_base_value rtl.h alias.cc
rtx mtcs_alias_get_reg_base_value (MtcsAlias *self,unsigned int regno)
{
  return (*self->reg_base_value)[regno];
}

/* If a value is known for REGNO, return it.  */
//原型 get_reg_known_value rtl.h alias.cc
rtx mtcs_alias_get_reg_known_value (MtcsAlias *self,unsigned int regno)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);

   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);

   if (regno >= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/){
      regno -= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/;
      if (regno < vec_safe_length (self->reg_known_value))
         return (*self->reg_known_value)[regno];
   }
   return NULL;
}

/* Set it.  */
static void set_reg_known_value (MtcsAlias *self,unsigned int regno, rtx val)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);

   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);

   if (regno >= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/){
      regno -= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/;
      if (regno < vec_safe_length (self->reg_known_value))
         (*self->reg_known_value)[regno] = val;
   }
}

/* Similarly for reg_known_equiv_p.  */
//原型 get_reg_known_equiv_p rtl.h alias.cc
bool mtcs_alias_get_reg_known_equiv_p (MtcsAlias *self,unsigned int regno)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);

   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);

   if (regno >= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/){
      regno -= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/;
      if (regno < vec_safe_length (self->reg_known_value))
         return bitmap_bit_p (self->reg_known_equiv_p, regno);
   }
   return false;
}

static void set_reg_known_equiv_p (MtcsAlias *self,unsigned int regno, bool val)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);

   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);
   if (regno >= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/){
      regno -= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/;
      if (regno < vec_safe_length (self->reg_known_value)){
         if (val)
            bitmap_set_bit (self->reg_known_equiv_p, regno);
         else
            bitmap_clear_bit (self->reg_known_equiv_p, regno);
      }
   }
}


/* Returns a canonical version of X, from the point of view alias
   analysis.  (For example, if X is a MEM whose address is a register,
   and the register has a known value (say a SYMBOL_REF), then a MEM
   whose address is the SYMBOL_REF is returned.)  */
//原型 canon_rtx rtl.h alias.cc
rtx mtcs_alias_canon_rtx (MtcsAlias *self,rtx x)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsSimplifyRtx *mtcsSimplifyRtx=mtcs_target_get_simplify_rtx(mtcsTarget);

   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);

   /* Recursively look for equivalences.  */
   if (REG_P (x) && REGNO (x) >=  firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/){
      rtx t = mtcs_alias_get_reg_known_value/*!get_reg_known_value*/(self,REGNO (x));
      if (t == x)
         return x;
      if (t)
         return mtcs_alias_canon_rtx/*!canon_rtx*/(self,t);
   }

   if (GET_CODE (x) == PLUS){
      rtx x0 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0));
      rtx x1 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 1));

      if (x0 != XEXP (x, 0) || x1 != XEXP (x, 1))
         return mtcs_simplify_rtx_gen_binary/*!simplify_gen_binary*/(mtcsSimplifyRtx,PLUS, GET_MODE (x), x0, x1);
   }

   /* This gives us much better alias analysis when called from
   the loop optimizer.   Note we want to leave the original
   MEM alone, but need to return the canonicalized MEM with
   all the flags with their original values.  */
   else if (MEM_P (x))
      x = mtcs_rtl_replace_equiv_address_nv/*!replace_equiv_address_nv*/(mtcsRTL,
            x, mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0)));

   return x;
}

/* Return true if X and Y are identical-looking rtx's.
   Expect that X and Y has been already canonicalized.

   We use the data in reg_known_value above to see if two registers with
   different numbers are, in fact, equivalent.  */
static bool rtx_equal_for_memref_p (MtcsAlias *self,const_rtx x, const_rtx y)
{
   int i;
   int j;
   enum rtx_code code;
   const char *fmt;

   if (x == 0 && y == 0)
      return true;
   if (x == 0 || y == 0)
      return false;

   if (x == y)
      return true;

   code = GET_CODE (x);
   /* Rtx's of different codes cannot be equal.  */
   if (code != GET_CODE (y))
      return false;

   /* (MULT:SI x y) and (MULT:HI x y) are NOT equivalent.
   (REG:SI x) and (REG:HI x) are NOT equivalent.  */

   if (GET_MODE (x) != GET_MODE (y))
      return false;

   /* Some RTL can be compared without a recursive examination.  */
   switch (code){
      case REG:
         return REGNO (x) == REGNO (y);

      case LABEL_REF:
         return label_ref_label (x) == label_ref_label (y);

      case SYMBOL_REF:
      {
         HOST_WIDE_INT distance = 0;
         return (compare_base_symbol_refs(self,x, y, &distance) == 1  && distance == 0);
      }

      case ENTRY_VALUE:
         /* This is magic, don't go through canonicalization et al.  */
         return rtx_equal_p (ENTRY_VALUE_EXP (x), ENTRY_VALUE_EXP (y));

      case VALUE:
      CASE_CONST_UNIQUE:
         /* Pointer equality guarantees equality for these nodes.  */
         return false;

      default:
         break;
   }

   /* canon_rtx knows how to handle plus.  No need to canonicalize.  */
   if (code == PLUS)
      return ((rtx_equal_for_memref_p(self,XEXP (x, 0), XEXP (y, 0))
         && rtx_equal_for_memref_p(self,XEXP (x, 1), XEXP (y, 1)))
         || (rtx_equal_for_memref_p(self,XEXP (x, 0), XEXP (y, 1))
         && rtx_equal_for_memref_p(self,XEXP (x, 1), XEXP (y, 0))));
   /* For commutative operations, the RTX match if the operand match in any
   order.  Also handle the simple binary and unary cases without a loop.  */
   if (COMMUTATIVE_P (x)){
      rtx xop0 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0));
      rtx yop0 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 0));
      rtx yop1 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 1));

      return ((rtx_equal_for_memref_p(self,xop0, yop0)
            && rtx_equal_for_memref_p(self,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 1)), yop1))
            || (rtx_equal_for_memref_p(self,xop0, yop1)
            && rtx_equal_for_memref_p(self,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 1)), yop0)));
   }else if (NON_COMMUTATIVE_P (x)){
      return (rtx_equal_for_memref_p(self,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0)),
            mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 0)))
            && rtx_equal_for_memref_p(self,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 1)),
            mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 1))));
   }else if (UNARY_P (x))
      return rtx_equal_for_memref_p(self,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0)),
            mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 0)));

   /* Compare the elements.  If any pair of corresponding elements
   fail to match, return false for the whole things.

   Limit cases to types which actually appear in addresses.  */

   fmt = GET_RTX_FORMAT (code);
   for (i = GET_RTX_LENGTH (code) - 1; i >= 0; i--){
      switch (fmt[i]){
         case 'i':
            if (XINT (x, i) != XINT (y, i))
               return false;
            break;

         case 'p':
            if (maybe_ne (SUBREG_BYTE (x), SUBREG_BYTE (y)))
               return false;
            break;

         case 'E':
            /* Two vectors must have the same length.  */
            if (XVECLEN (x, i) != XVECLEN (y, i))
               return false;

            /* And the corresponding elements must match.  */
            for (j = 0; j < XVECLEN (x, i); j++)
               if (rtx_equal_for_memref_p(self,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XVECEXP (x, i, j)),
                     mtcs_alias_canon_rtx/*!canon_rtx*/(self,XVECEXP (y, i, j))) == 0)
                  return false;
            break;

         case 'e':
            if (rtx_equal_for_memref_p(self,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, i)),
                  mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, i))) == 0)
               return false;
            break;

         /* This can happen for asm operands.  */
         case 's':
            if (strcmp (XSTR (x, i), XSTR (y, i)))
               return false;
            break;

         /* This can happen for an asm which clobbers memory.  */
         case '0':
            break;

         /* It is believed that rtx's at this level will never
         contain anything but integers and other rtx's,
         except for within LABEL_REFs and SYMBOL_REFs.  */
         default:
            gcc_unreachable ();
      }
   }
   return true;
}

static rtx find_base_term (MtcsAlias *self,rtx x, vec<std::pair<cselib_val *,
                 struct elt_loc_list *> > &visited_vals)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);
   MtcsCseLib *mtcsCseLib=mtcs_target_get_cse_lib(mtcsTarget);
   MtcsExplow *mtcsExplow=mtcs_target_get_explow(mtcsTarget);
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   cselib_val *val;
   struct elt_loc_list *l, *f;
   rtx ret;
   scalar_int_mode int_mode;

   //#if defined (FIND_BASE_TERM) host=1 nvptx=0
   //  /* Try machine-dependent ways to find the base term.  */
   //  x = FIND_BASE_TERM (x);
   //#endif

   switch (GET_CODE (x)){
      case REG:
         return REG_BASE_VALUE (x);

      case TRUNCATE:
         /* As we do not know which address space the pointer is referring to, we can
         handle this only if the target does not support different pointer or
         address modes depending on the address space.  */
         if (!mtcs_target_target_default_pointer_address_modes_p/*!target_default_pointer_address_modes_p*/(mtcsTarget))
            return 0;
         if (!mtcs_mode_is_a<scalar_int_mode>(mtcsMode,GET_MODE (x), &int_mode)
         || mtcs_mode_get_precision/*!GET_MODE_PRECISION*/(mtcsMode,int_mode)
         < mtcs_mode_get_precision/*!GET_MODE_PRECISION*/(mtcsMode,mtcs_mode_get_Pmode(mtcsMode)))
            return 0;
      /* Fall through.  */
      case HIGH:
      case PRE_INC:
      case PRE_DEC:
      case POST_INC:
      case POST_DEC:
      case PRE_MODIFY:
      case POST_MODIFY:
         return find_base_term(self,XEXP (x, 0), visited_vals);

      case ZERO_EXTEND:
      case SIGN_EXTEND:   /* Used for Alpha/NT pointers */
         /* As we do not know which address space the pointer is referring to, we can
         handle this only if the target does not support different pointer or
         address modes depending on the address space.  */
         if (!mtcs_target_target_default_pointer_address_modes_p/*!target_default_pointer_address_modes_p*/(mtcsTarget))
            return 0;

         {
            rtx temp = find_base_term(self,XEXP (x, 0), visited_vals);

            if (temp != 0 && CONSTANT_P (temp))
               temp = mtcs_explow_convert_memory_address/*!convert_memory_address*/(mtcsExplow,mtcs_mode_get_Pmode(mtcsMode), temp);

            return temp;
         }

      case VALUE:
         val = CSELIB_VAL_PTR (x);
         ret = NULL_RTX;

         if (!val)
            return ret;

         if (mtcs_cse_lib_cselib_sp_based_value_p/*!cselib_sp_based_value_p*/(mtcsCseLib,val))
            return static_reg_base_value[mtcs_reg_get_stack_pointer_regnum/*!STACK_POINTER_REGNUM*/(mtcsReg)];

         if (visited_vals.length () > (unsigned) mtcsOptionsItem->x_param_max_find_base_term_values)
            return ret;

         f = val->locs;
         /* Reset val->locs to avoid infinite recursion.  */
         if (f)
            visited_vals.safe_push (std::make_pair (val, f));
         val->locs = NULL;

         for (l = f; l; l = l->next)
            if (GET_CODE (l->loc) == VALUE
            && CSELIB_VAL_PTR (l->loc)->locs
            && !CSELIB_VAL_PTR (l->loc)->locs->next
            && CSELIB_VAL_PTR (l->loc)->locs->loc == x)
               continue;
            else if ((ret = find_base_term(self,l->loc, visited_vals)) != 0)
               break;

         return ret;

      case LO_SUM:
         /* The standard form is (lo_sum reg sym) so look only at the
         second operand.  */
         return find_base_term(self,XEXP (x, 1), visited_vals);

      case CONST:
         x = XEXP (x, 0);
         if (GET_CODE (x) != PLUS && GET_CODE (x) != MINUS)
            return 0;
      /* Fall through.  */
      case PLUS:
      case MINUS:
      {
         rtx tmp1 = XEXP (x, 0);
         rtx tmp2 = XEXP (x, 1);

         /* This is a little bit tricky since we have to determine which of
         the two operands represents the real base address.  Otherwise this
         routine may return the index register instead of the base register.

         That may cause us to believe no aliasing was possible, when in
         fact aliasing is possible.

         We use a few simple tests to guess the base register.  Additional
         tests can certainly be added.  For example, if one of the operands
         is a shift or multiply, then it must be the index register and the
         other operand is the base register.  */

         if (tmp1 == mtcs_rtl_get_pic_offset_table_rtx/*!pic_offset_table_rtx*/(mtcsRTL) && CONSTANT_P (tmp2))
            return find_base_term(self,tmp2, visited_vals);

         if (CONST_INT_P (tmp1))
            std::swap (tmp1, tmp2);

         /* We can only handle binary operators when one of the operands
         never leads to a base value.  */
         if (CONST_INT_P (tmp2))
            return find_base_term(self,tmp1, visited_vals);

         /* We could not determine which of the two operands was the
         base register and which was the index.  So we can determine
         nothing from the base alias check.  */
         return 0;
      }

      case AND:
         /* Look through aligning ANDs.  And AND with zero or one with
         the LSB set isn't one (see for example PR92462).  */
         if (CONST_INT_P (XEXP (x, 1))
         && INTVAL (XEXP (x, 1)) != 0
         && (INTVAL (XEXP (x, 1)) & 1) == 0)
            return find_base_term(self,XEXP (x, 0), visited_vals);
         return 0;

      case SYMBOL_REF:
      case LABEL_REF:
         return x;

      default:
         return 0;
   }
}

/* Wrapper around the worker above which removes locs from visited VALUEs
   to avoid visiting them multiple times.  We unwind that changes here.  */

static rtx find_base_term (MtcsAlias *self,rtx x)
{
  auto_vec<std::pair<cselib_val *, struct elt_loc_list *>, 32> visited_vals;
  rtx res = find_base_term(self,x, visited_vals);
  for (unsigned i = 0; i < visited_vals.length (); ++i)
    visited_vals[i].first->locs = visited_vals[i].second;
  return res;
}

/* Return true if accesses to address X may alias accesses based
   on the stack pointer.  */
//原型 may_be_sp_based_p rtl.h alias.cc
bool mtcs_alias_may_be_sp_based_p (MtcsAlias *self,rtx x)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;// static_reg_base_value 需要mtcsRTL
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);//
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);

   rtx base = find_base_term(self,x);
   return !base || base == static_reg_base_value[mtcs_reg_get_stack_pointer_regnum/*!STACK_POINTER_REGNUM*/(mtcsReg)];
}

/* BASE1 and BASE2 are decls.  Return 1 if they refer to same object, 0
   if they refer to different objects and -1 if we cannot decide.  */
//原型 compare_base_decls alias.h alias.cc
int mtcs_alias_compare_base_decls (MtcsAlias *self,tree base1, tree base2)
{
   int ret;
   gcc_checking_assert (DECL_P (base1) && DECL_P (base2));
   if (base1 == base2)
      return 1;

   /* If we have two register decls with register specification we
   cannot decide unless their assembler names are the same.  */
   if (VAR_P (base1)
   && VAR_P (base2)
   && DECL_HARD_REGISTER (base1)
   && DECL_HARD_REGISTER (base2)
   && DECL_ASSEMBLER_NAME_SET_P (base1)
   && DECL_ASSEMBLER_NAME_SET_P (base2)) {
      if (DECL_ASSEMBLER_NAME_RAW (base1) == DECL_ASSEMBLER_NAME_RAW (base2))
         return 1;
      return -1;
   }

   /* Declarations of non-automatic variables may have aliases.  All other
   decls are unique.  */
   if (!decl_in_symtab_p (base1)  || !decl_in_symtab_p (base2))
      return 0;

   /* Don't cause symbols to be inserted by the act of checking.  */
   symtab_node *node1 = symtab_node::get (base1);
   if (!node1)
      return 0;
   symtab_node *node2 = symtab_node::get (base2);
   if (!node2)
      return 0;

   ret = node1->equal_address_to (node2, true);
   return ret;
}

/* Compare SYMBOL_REFs X_BASE and Y_BASE.

   - Return 1 if Y_BASE - X_BASE is constant, adding that constant
     to *DISTANCE if DISTANCE is nonnull.

   - Return 0 if no accesses based on X_BASE can alias Y_BASE.

   - Return -1 if one of the two results applies, but we can't tell
     which at compile time.  Update DISTANCE in the same way as
     for a return value of 1, for the case in which that holds.  */
static int compare_base_symbol_refs (MtcsAlias *self,const_rtx x_base, const_rtx y_base,
           HOST_WIDE_INT *distance)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;// static_reg_base_value 需要mtcsRTL
   MtcsAsm *mtcsAsm = mtcs_target_get_asm(mtcsTarget);//

   tree x_decl = SYMBOL_REF_DECL (x_base);
   tree y_decl = SYMBOL_REF_DECL (y_base);
   bool binds_def = true;
   bool swap = false;

   if (XSTR (x_base, 0) == XSTR (y_base, 0))
      return 1;
   if (x_decl && y_decl)
      return mtcs_alias_compare_base_decls/*!compare_base_decls*/(self,x_decl, y_decl);
   if (x_decl || y_decl){
      if (!x_decl){
         swap = true;
         std::swap (x_decl, y_decl);
         std::swap (x_base, y_base);
      }
      /* We handle specially only section anchors.  Other symbols are
      either equal (via aliasing) or refer to different objects.  */
      if (!SYMBOL_REF_HAS_BLOCK_INFO_P (y_base))
         return -1;
      /* Anchors contains static VAR_DECLs and CONST_DECLs.  We are safe
      to ignore CONST_DECLs because they are readonly.  */
      if (!VAR_P (x_decl) || (!TREE_STATIC (x_decl) && !TREE_PUBLIC (x_decl)))
         return 0;

      symtab_node *x_node = symtab_node::get_create (x_decl)->ultimate_alias_target ();
      /* External variable cannot be in section anchor.  */
      if (!x_node->definition)
         return 0;
      x_base = XEXP (mtcs_asm_decl_rtl/*!DECL_RTL*/(mtcsAsm,x_node->decl), 0);
      /* If not in anchor, we can disambiguate.  */
      if (!SYMBOL_REF_HAS_BLOCK_INFO_P (x_base))
         return 0;

      /* We have an alias of anchored variable.  If it can be interposed;
      we must assume it may or may not alias its anchor.  */
      binds_def = decl_binds_to_current_def_p (x_decl);
   }
   /* If we have variable in section anchor, we can compare by offset.  */
   if (SYMBOL_REF_HAS_BLOCK_INFO_P (x_base)  && SYMBOL_REF_HAS_BLOCK_INFO_P (y_base)){
      if (SYMBOL_REF_BLOCK (x_base) != SYMBOL_REF_BLOCK (y_base))
         return 0;
      if (distance)
         *distance += (swap ? -1 : 1) * (SYMBOL_REF_BLOCK_OFFSET (y_base) - SYMBOL_REF_BLOCK_OFFSET (x_base));
      return binds_def ? 1 : -1;
   }
   /* Either the symbols are equal (via aliasing) or they refer to
   different objects.  */
   return -1;
}

/* Return false if the addresses X and Y are known to point to different
   objects, true if they might be pointers to the same object.  */

static bool base_alias_check (MtcsAlias *self,rtx x, rtx x_base, rtx y, rtx y_base,
        machine_mode x_mode, machine_mode y_mode)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   /* If the address itself has no known base see if a known equivalent
   value has one.  If either address still has no known base, nothing
   is known about aliasing.  */
   if (x_base == 0){
      rtx x_c;

      if (! mtcsOptionsItem->x_flag_expensive_optimizations || (x_c = mtcs_alias_canon_rtx/*!canon_rtx*/(self,x)) == x)
         return true;

      x_base = find_base_term(self,x_c);
      if (x_base == 0)
         return true;
   }

   if (y_base == 0) {
      rtx y_c;
      if (! mtcsOptionsItem->x_flag_expensive_optimizations || (y_c = mtcs_alias_canon_rtx/*!canon_rtx*/(self,y)) == y)
         return true;

      y_base = find_base_term(self,y_c);
      if (y_base == 0)
         return true;
   }

   /* If the base addresses are equal nothing is known about aliasing.  */
   if (rtx_equal_p (x_base, y_base))
      return true;

   /* The base addresses are different expressions.  If they are not accessed
   via AND, there is no conflict.  We can bring knowledge of object
   alignment into play here.  For example, on alpha, "char a, b;" can
   alias one another, though "char a; long b;" cannot.  AND addresses may
   implicitly alias surrounding objects; i.e. unaligned access in DImode
   via AND address can alias all surrounding object types except those
   with aligment 8 or higher.  */
   if (GET_CODE (x) == AND && GET_CODE (y) == AND)
      return true;
   if (GET_CODE (x) == AND
   && (!CONST_INT_P (XEXP (x, 1))
   || (int) mtcs_mode_get_unit_size/*!GET_MODE_UNIT_SIZE*/(mtcsMode,y_mode) < -INTVAL (XEXP (x, 1))))
      return true;
   if (GET_CODE (y) == AND  && (!CONST_INT_P (XEXP (y, 1))
   || (int) mtcs_mode_get_unit_size/*!GET_MODE_UNIT_SIZE*/(mtcsMode,x_mode) < -INTVAL (XEXP (y, 1))))
      return true;

   /* Differing symbols not accessed via AND never alias.  */
   if (GET_CODE (x_base) == SYMBOL_REF && GET_CODE (y_base) == SYMBOL_REF)
      return compare_base_symbol_refs(self,x_base, y_base) != 0;

   if (GET_CODE (x_base) != ADDRESS && GET_CODE (y_base) != ADDRESS)
      return false;

   if (unique_base_value_p(self,x_base) || unique_base_value_p(self,y_base))
      return false;

   return true;
}

/* Return TRUE if EXPR refers to a VALUE whose uid is greater than
   (or equal to) that of V.  */
//不移植
static bool refs_newer_value_p (const_rtx expr, rtx v)
{
   int minuid = CSELIB_VAL_PTR (v)->uid;
   subrtx_iterator::array_type array;
   FOR_EACH_SUBRTX (iter, array, expr, NONCONST)
      if (GET_CODE (*iter) == VALUE && CSELIB_VAL_PTR (*iter)->uid >= minuid)
   return true;
   return false;
}

/* Convert the address X into something we can use.  This is done by returning
   it unchanged unless it is a VALUE or VALUE +/- constant; for VALUE
   we call cselib to get a more useful rtx.  */
//原型 get_addr rtl.h alias.cc
rtx mtcs_alias_get_addr (MtcsAlias *self,rtx x)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsSimplifyRtx *mtcsSimplifyRtx=mtcs_target_get_simplify_rtx(mtcsTarget);
   MtcsCseLib *mtcsCseLib=mtcs_target_get_cse_lib(mtcsTarget);

   cselib_val *v;
   struct elt_loc_list *l;

   if (GET_CODE (x) != VALUE){
      if ((GET_CODE (x) == PLUS || GET_CODE (x) == MINUS)
      && GET_CODE (XEXP (x, 0)) == VALUE
      && CONST_SCALAR_INT_P (XEXP (x, 1))){
         rtx op0 = mtcs_alias_get_addr/*!get_addr*/(self,XEXP (x, 0));
         if (op0 != XEXP (x, 0)){
            poly_int64 c;
            if (GET_CODE (x) == PLUS && poly_int_rtx_p (XEXP (x, 1), &c))
               return mtcs_rtl_plus_constant/*!plus_constant*/(mtcsRTL,GET_MODE (x), op0, c);
            return mtcs_simplify_rtx_gen_binary/*!simplify_gen_binary*/(mtcsSimplifyRtx,GET_CODE (x),
                  GET_MODE (x),op0, XEXP (x, 1));
         }
      }
      return x;
   }
   v = CSELIB_VAL_PTR (x);
   if (v){
      bool have_equivs = mtcs_cse_lib_cselib_have_permanent_equivalences/*!cselib_have_permanent_equivalences*/(mtcsCseLib);
      if (have_equivs)
         v = canonical_cselib_val (v);
      for (l = v->locs; l; l = l->next)
         if (CONSTANT_P (l->loc))
            return l->loc;
      for (l = v->locs; l; l = l->next)
         if (!REG_P (l->loc) && !MEM_P (l->loc)
         /* Avoid infinite recursion when potentially dealing with
         var-tracking artificial equivalences, by skipping the
         equivalences themselves, and not choosing expressions
         that refer to newer VALUEs.  */
         && (!have_equivs
         || (GET_CODE (l->loc) != VALUE
         && !refs_newer_value_p (l->loc, x))))
            return l->loc;
      if (have_equivs){
         for (l = v->locs; l; l = l->next)
            if (REG_P (l->loc) || (GET_CODE (l->loc) != VALUE && !refs_newer_value_p (l->loc, x)))
               return l->loc;
         /* Return the canonical value.  */
         return v->val_rtx;
      }
      if (v->locs)
         return v->locs->loc;
   }
   return x;
}

/*  Return the address of the (N_REFS + 1)th memory reference to ADDR
    where SIZE is the size in bytes of the memory reference.  If ADDR
    is not modified by the memory reference then ADDR is returned.  */

static rtx addr_side_effect_eval (MtcsAlias *self,rtx addr, poly_int64 size, int n_refs)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);

   poly_int64 offset = 0;

   switch (GET_CODE (addr)){
      case PRE_INC:
         offset = (n_refs + 1) * size;
         break;
      case PRE_DEC:
         offset = -(n_refs + 1) * size;
         break;
      case POST_INC:
         offset = n_refs * size;
         break;
      case POST_DEC:
         offset = -n_refs * size;
         break;

      default:
         return addr;
   }

   addr = mtcs_rtl_plus_constant/*!plus_constant*/(mtcsRTL,GET_MODE (addr), XEXP (addr, 0), offset);
   addr = mtcs_alias_canon_rtx/*!canon_rtx*/(self,addr);

   return addr;
}

/* Return TRUE if an object X sized at XSIZE bytes and another object
   Y sized at YSIZE bytes, starting C bytes after X, may overlap.  If
   any of the sizes is zero, assume an overlap, otherwise use the
   absolute value of the sizes as the actual sizes.  */
//不移植
static inline bool offset_overlap_p (poly_int64 c, poly_int64 xsize, poly_int64 ysize)
{
  if (known_eq (xsize, 0) || known_eq (ysize, 0))
    return true;

  if (maybe_ge (c, 0))
    return maybe_gt (maybe_lt (xsize, 0) ? -xsize : xsize, c);
  else
    return maybe_gt (maybe_lt (ysize, 0) ? -ysize : ysize, -c);
}

/* Return one if X and Y (memory addresses) reference the
   same location in memory or if the references overlap.
   Return zero if they do not overlap, else return
   minus one in which case they still might reference the same location.

   C is an offset accumulator.  When
   C is nonzero, we are testing aliases between X and Y + C.
   XSIZE is the size in bytes of the X reference,
   similarly YSIZE is the size in bytes for Y.
   Expect that canon_rtx has been already called for X and Y.

   If XSIZE or YSIZE is zero, we do not know the amount of memory being
   referenced (the reference was BLKmode), so make the most pessimistic
   assumptions.

   If XSIZE or YSIZE is negative, we may access memory outside the object
   being referenced as a side effect.  This can happen when using AND to
   align memory references, as is done on the Alpha.

   Nice to notice that varying addresses cannot conflict with fp if no
   local variables had their addresses taken, but that's too hard now.

   ???  Contrary to the tree alias oracle this does not return
   one for X + non-constant and Y + non-constant when X and Y are equal.
   If that is fixed the TBAA hack for union type-punning can be removed.  */

static int memrefs_conflict_p (MtcsAlias *self,poly_int64 xsize, rtx x, poly_int64 ysize, rtx y,
          poly_int64 c)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);

   if (GET_CODE (x) == VALUE){
      if (REG_P (y)){
         struct elt_loc_list *l = NULL;
         if (CSELIB_VAL_PTR (x))
            for (l = canonical_cselib_val (CSELIB_VAL_PTR (x))->locs; l; l = l->next)
               if (REG_P (l->loc) && rtx_equal_for_memref_p(self,l->loc, y))
                  break;
         if (l)
            x = y;
         else
            x = mtcs_alias_get_addr/*!get_addr*/(self,x);
      }
      /* Don't call get_addr if y is the same VALUE.  */
      else if (x != y)
         x = mtcs_alias_get_addr/*!get_addr*/(self,x);
   }

   if (GET_CODE (y) == VALUE){
      if (REG_P (x)){
         struct elt_loc_list *l = NULL;
         if (CSELIB_VAL_PTR (y))
            for (l = canonical_cselib_val (CSELIB_VAL_PTR (y))->locs; l; l = l->next)
               if (REG_P (l->loc) && rtx_equal_for_memref_p(self,l->loc, x))
                  break;
         if (l)
            y = x;
         else
            y = mtcs_alias_get_addr/*!get_addr*/(self,y);
      }
      /* Don't call get_addr if x is the same VALUE.  */
      else if (y != x)
         y = mtcs_alias_get_addr/*!get_addr*/(self,y);
   }

   if (GET_CODE (x) == HIGH)
      x = XEXP (x, 0);
   else if (GET_CODE (x) == LO_SUM)
      x = XEXP (x, 1);
   else
      x = addr_side_effect_eval(self,x, maybe_lt (xsize, 0) ? -xsize : xsize, 0);
   if (GET_CODE (y) == HIGH)
      y = XEXP (y, 0);
   else if (GET_CODE (y) == LO_SUM)
      y = XEXP (y, 1);
   else
      y = addr_side_effect_eval(self,y, maybe_lt (ysize, 0) ? -ysize : ysize, 0);

   if (GET_CODE (x) == SYMBOL_REF && GET_CODE (y) == SYMBOL_REF){
      HOST_WIDE_INT distance = 0;
      int cmp = compare_base_symbol_refs(self,x, y, &distance);

      /* If both decls are the same, decide by offsets.  */
      if (cmp == 1)
         return offset_overlap_p (c + distance, xsize, ysize);
      /* Assume a potential overlap for symbolic addresses that went
      through alignment adjustments (i.e., that have negative
      sizes), because we can't know how far they are from each
      other.  */
      if (maybe_lt (xsize, 0) || maybe_lt (ysize, 0))
         return -1;
      /* If decls are different or we know by offsets that there is no overlap,
      we win.  */
      if (!cmp || !offset_overlap_p (c + distance, xsize, ysize))
         return 0;
      /* Decls may or may not be different and offsets overlap....*/
      return -1;
   }else if (rtx_equal_for_memref_p(self,x, y)){
      return offset_overlap_p (c, xsize, ysize);
   }

   /* This code used to check for conflicts involving stack references and
   globals but the base address alias code now handles these cases.  */

   if (GET_CODE (x) == PLUS){
   /* The fact that X is canonicalized means that this
   PLUS rtx is canonicalized.  */
   rtx x0 = XEXP (x, 0);
   rtx x1 = XEXP (x, 1);

   /* However, VALUEs might end up in different positions even in
   canonical PLUSes.  Comparing their addresses is enough.  */
   if (x0 == y)
      return memrefs_conflict_p(self,xsize, x1, ysize, const0_rtx, c);
   else if (x1 == y)
      return memrefs_conflict_p(self,xsize, x0, ysize, const0_rtx, c);

   poly_int64 cx1, cy1;
   if (GET_CODE (y) == PLUS){
      /* The fact that Y is canonicalized means that this
      PLUS rtx is canonicalized.  */
      rtx y0 = XEXP (y, 0);
      rtx y1 = XEXP (y, 1);

      if (x0 == y1)
         return memrefs_conflict_p(self,xsize, x1, ysize, y0, c);
      if (x1 == y0)
         return memrefs_conflict_p(self,xsize, x0, ysize, y1, c);

      if (rtx_equal_for_memref_p(self,x1, y1))
         return memrefs_conflict_p(self,xsize, x0, ysize, y0, c);
      if (rtx_equal_for_memref_p(self,x0, y0))
         return memrefs_conflict_p(self,xsize, x1, ysize, y1, c);
      if (poly_int_rtx_p (x1, &cx1)){
         if (poly_int_rtx_p (y1, &cy1))
            return memrefs_conflict_p(self,xsize, x0, ysize, y0, c - cx1 + cy1);
         else
            return memrefs_conflict_p(self,xsize, x0, ysize, y, c - cx1);
      }else if (poly_int_rtx_p (y1, &cy1))
         return memrefs_conflict_p(self,xsize, x, ysize, y0, c + cy1);

      return -1;
   }else if (poly_int_rtx_p (x1, &cx1))
      return memrefs_conflict_p(self,xsize, x0, ysize, y, c - cx1);
   }else if (GET_CODE (y) == PLUS){
      /* The fact that Y is canonicalized means that this
      PLUS rtx is canonicalized.  */
      rtx y0 = XEXP (y, 0);
      rtx y1 = XEXP (y, 1);

      if (x == y0)
         return memrefs_conflict_p(self,xsize, const0_rtx, ysize, y1, c);
      if (x == y1)
         return memrefs_conflict_p(self,xsize, const0_rtx, ysize, y0, c);

      poly_int64 cy1;
      if (poly_int_rtx_p (y1, &cy1))
         return memrefs_conflict_p(self,xsize, x, ysize, y0, c + cy1);
      else
         return -1;
   }

   if (GET_CODE (x) == GET_CODE (y))
      switch (GET_CODE (x)){
         case MULT:
         {
            /* Handle cases where we expect the second operands to be the
            same, and check only whether the first operand would conflict
            or not.  */
            rtx x0, y0;
            rtx x1 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 1));
            rtx y1 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 1));
            if (! rtx_equal_for_memref_p(self,x1, y1))
               return -1;
            x0 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0));
            y0 = mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 0));
            if (rtx_equal_for_memref_p(self,x0, y0))
               return offset_overlap_p (c, xsize, ysize);

            /* Can't properly adjust our sizes.  */
            poly_int64 c1;
            if (!poly_int_rtx_p (x1, &c1)
            || !can_div_trunc_p (xsize, c1, &xsize)
            || !can_div_trunc_p (ysize, c1, &ysize)
            || !can_div_trunc_p (c, c1, &c))
               return -1;
            return memrefs_conflict_p(self,xsize, x0, ysize, y0, c);
         }

         default:
            break;
      }

   /* Deal with alignment ANDs by adjusting offset and size so as to
   cover the maximum range, without taking any previously known
   alignment into account.  Make a size negative after such an
   adjustments, so that, if we end up with e.g. two SYMBOL_REFs, we
   assume a potential overlap, because they may end up in contiguous
   memory locations and the stricter-alignment access may span over
   part of both.  */
   if (GET_CODE (x) == AND && CONST_INT_P (XEXP (x, 1))){
      HOST_WIDE_INT sc = INTVAL (XEXP (x, 1));
      unsigned HOST_WIDE_INT uc = sc;
      if (sc < 0 && pow2_or_zerop (-uc)){
         if (maybe_gt (xsize, 0))
            xsize = -xsize;
         if (maybe_ne (xsize, 0))
            xsize += sc + 1;
         c -= sc + 1;
         return memrefs_conflict_p(self,xsize, mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0)),ysize, y, c);
      }
   }

   if (GET_CODE (y) == AND && CONST_INT_P (XEXP (y, 1))){
      HOST_WIDE_INT sc = INTVAL (XEXP (y, 1));
      unsigned HOST_WIDE_INT uc = sc;
      if (sc < 0 && pow2_or_zerop (-uc)){
         if (maybe_gt (ysize, 0))
            ysize = -ysize;
         if (maybe_ne (ysize, 0))
            ysize += sc + 1;
         c += sc + 1;
         return memrefs_conflict_p(self,xsize, x,ysize, mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 0)), c);
      }
   }

   if (CONSTANT_P (x)){
      poly_int64 cx, cy;
      if (poly_int_rtx_p (x, &cx) && poly_int_rtx_p (y, &cy)){
         c += cy - cx;
         return offset_overlap_p (c, xsize, ysize);
      }

      if (GET_CODE (x) == CONST){
         if (GET_CODE (y) == CONST)
            return memrefs_conflict_p(self,xsize, mtcs_alias_canon_rtx/*!canon_rtx*/(self,
                  XEXP (x, 0)),ysize, mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 0)), c);
         else
            return memrefs_conflict_p(self,xsize, mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (x, 0)),ysize, y, c);
      }
      if (GET_CODE (y) == CONST)
         return memrefs_conflict_p(self,xsize, x, ysize,mtcs_alias_canon_rtx/*!canon_rtx*/(self,XEXP (y, 0)), c);

      /* Assume a potential overlap for symbolic addresses that went
      through alignment adjustments (i.e., that have negative
      sizes), because we can't know how far they are from each
      other.  */
      if (CONSTANT_P (y))
         return (maybe_lt (xsize, 0) || maybe_lt (ysize, 0) || offset_overlap_p (c, xsize, ysize));

      return -1;
   }

   return -1;
}

/* Functions to compute memory dependencies.

   Since we process the insns in execution order, we can build tables
   to keep track of what registers are fixed (and not aliased), what registers
   are varying in known ways, and what registers are varying in unknown
   ways.

   If both memory references are volatile, then there must always be a
   dependence between the two references, since their order cannot be
   changed.  A volatile and non-volatile reference can be interchanged
   though.

   We also must allow AND addresses, because they may generate accesses
   outside the object being referenced.  This is used to generate aligned
   addresses from unaligned addresses, for instance, the alpha
   storeqi_unaligned pattern.  */

/* Read dependence: X is read after read in MEM takes place.  There can
   only be a dependence here if both reads are volatile, or if either is
   an explicit barrier.  */
//原型 read_dependence rtl.h alias.cc
bool mtcs_alias_read_dependence (MtcsAlias *self,const_rtx mem, const_rtx x)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);

   if (MEM_VOLATILE_P (x) && MEM_VOLATILE_P (mem))
      return true;
   if (mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,x) == ALIAS_SET_MEMORY_BARRIER
         || mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem) == ALIAS_SET_MEMORY_BARRIER)
      return true;
   return false;
}

/* Look at the bottom of the COMPONENT_REF list for a DECL, and return it.  */
//不移植
static tree decl_for_component_ref (tree x)
{
   do{
      x = TREE_OPERAND (x, 0);
   }while (x && TREE_CODE (x) == COMPONENT_REF);

   return x && DECL_P (x) ? x : NULL_TREE;
}

/* Walk up the COMPONENT_REF list in X and adjust *OFFSET to compensate
   for the offset of the field reference.  *KNOWN_P says whether the
   offset is known.  */

static void adjust_offset_for_component_ref(MtcsAlias *self,tree x, bool *known_p,poly_int64 *offset)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsTree  *mtcsTree=mtcs_target_get_tree(mtcsTarget);

   if (!*known_p)
      return;
   do{
      tree xoffset = component_ref_field_offset (x);
      tree field = TREE_OPERAND (x, 1);
      if (!poly_int_tree_p (xoffset)){
         *known_p = false;
         return;
      }

      poly_offset_int woffset= (wi::to_poly_offset (xoffset)
            + (wi::to_offset (DECL_FIELD_BIT_OFFSET (field)) >> LOG2_BITS_PER_UNIT) + *offset);
      if (!woffset.to_shwi (offset)){
         *known_p = false;
         return;
      }

      x = TREE_OPERAND (x, 0);
   }while (x && TREE_CODE (x) == COMPONENT_REF);
}

/* Return true if we can determine the exprs corresponding to memrefs
   X and Y and they do not overlap.
   If LOOP_VARIANT is set, skip offset-based disambiguation */
//原型 nonoverlapping_memrefs_p alias.h alias.cc
bool mtcs_alias_nonoverlapping_memrefs_p (MtcsAlias *self,const_rtx x, const_rtx y, bool loop_invariant)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsGimpleExpr *mtcsGimpleExpr=mtcs_target_get_gimple_expr(mtcsTarget);
   MtcsAsm *mtcsAsm = mtcs_target_get_asm(mtcsTarget);

   tree exprx = mtcs_rtl_get_mem_expr/*!MEM_EXPR*/(mtcsRTL,x), expry = mtcs_rtl_get_mem_expr/*!MEM_EXPR*/(mtcsRTL,y);
   rtx rtlx, rtly;
   rtx basex, basey;
   bool moffsetx_known_p, moffsety_known_p;
   poly_int64 moffsetx = 0, moffsety = 0;
   poly_int64 offsetx = 0, offsety = 0, sizex, sizey;

   /* Unless both have exprs, we can't tell anything.  */
   if (exprx == 0 || expry == 0)
      return false;

   /* For spill-slot accesses make sure we have valid offsets.  */
   if ((exprx == mtcs_rtl_get_spill_slot_decl/*!get_spill_slot_decl*/(mtcsRTL,false)
   && ! mtcs_rtl_is_mem_offset_known_p/*!MEM_OFFSET_KNOWN_P*/(mtcsRTL,x))
   || (expry ==mtcs_rtl_get_spill_slot_decl/*!get_spill_slot_decl*/(mtcsRTL,false)
   && ! mtcs_rtl_is_mem_offset_known_p/*!MEM_OFFSET_KNOWN_P*/(mtcsRTL,y)))
      return false;

   /* If the field reference test failed, look at the DECLs involved.  */
   moffsetx_known_p = mtcs_rtl_is_mem_offset_known_p/*!MEM_OFFSET_KNOWN_P*/(mtcsRTL,x);
   if (moffsetx_known_p)
      moffsetx = mtcs_rtl_get_mem_offset/*!MEM_OFFSET*/(mtcsRTL,x);
   if (TREE_CODE (exprx) == COMPONENT_REF){
      tree t = decl_for_component_ref (exprx);//不移植
      if (! t)
         return false;
      adjust_offset_for_component_ref(self,exprx, &moffsetx_known_p, &moffsetx);
      exprx = t;
   }

   moffsety_known_p = mtcs_rtl_is_mem_offset_known_p/*!MEM_OFFSET_KNOWN_P*/(mtcsRTL,y);
   if (moffsety_known_p)
      moffsety = mtcs_rtl_get_mem_offset/*!MEM_OFFSET*/(mtcsRTL,y);
   if (TREE_CODE (expry) == COMPONENT_REF){
      tree t = decl_for_component_ref (expry);
      if (! t)
         return false;
      adjust_offset_for_component_ref(self,expry, &moffsety_known_p, &moffsety);
      expry = t;
   }

   if (! DECL_P (exprx) || ! DECL_P (expry))
      return false;

   /* If we refer to different gimple registers, or one gimple register
   and one non-gimple-register, we know they can't overlap.  First,
   gimple registers don't have their addresses taken.  Now, there
   could be more than one stack slot for (different versions of) the
   same gimple register, but we can presumably tell they don't
   overlap based on offsets from stack base addresses elsewhere.
   It's important that we don't proceed to DECL_RTL, because gimple
   registers may not pass DECL_RTL_SET_P, and make_decl_rtl won't be
   able to do anything about them since no SSA information will have
   remained to guide it.  */
   if (mtcs_gimple_expr_is_gimple_reg/*!is_gimple_reg*/(mtcsGimpleExpr,exprx)
         || mtcs_gimple_expr_is_gimple_reg/*!is_gimple_reg*/(mtcsGimpleExpr,expry))
      return exprx != expry
         || (moffsetx_known_p && moffsety_known_p
         && mtcs_rtl_is_mem_size_known_p/*!MEM_SIZE_KNOWN_P*/(mtcsRTL,x)
         && mtcs_rtl_is_mem_size_known_p/*!MEM_SIZE_KNOWN_P*/(mtcsRTL,y)
         && !offset_overlap_p (moffsety - moffsetx,
         mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,x), mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,y)));

   /* With invalid code we can end up storing into the constant pool.
   Bail out to avoid ICEing when creating RTL for this.
   See gfortran.dg/lto/20091028-2_0.f90.  */
   if (TREE_CODE (exprx) == CONST_DECL || TREE_CODE (expry) == CONST_DECL)
      return true;

   /* If one decl is known to be a function or label in a function and
   the other is some kind of data, they can't overlap.  */
   if ((TREE_CODE (exprx) == FUNCTION_DECL
   || TREE_CODE (exprx) == LABEL_DECL)
   != (TREE_CODE (expry) == FUNCTION_DECL
   || TREE_CODE (expry) == LABEL_DECL))
      return true;

   /* If either of the decls doesn't have DECL_RTL set (e.g. marked as
   living in multiple places), we can't tell anything.  Exception
   are FUNCTION_DECLs for which we can create DECL_RTL on demand.  */
   if ((!DECL_RTL_SET_P (exprx) && TREE_CODE (exprx) != FUNCTION_DECL)
   || (!DECL_RTL_SET_P (expry) && TREE_CODE (expry) != FUNCTION_DECL))
      return false;

   rtlx = mtcs_asm_decl_rtl/*!DECL_RTL*/(mtcsAsm,exprx);
   rtly = mtcs_asm_decl_rtl/*!DECL_RTL*/(mtcsAsm,expry);

   /* If either RTL is not a MEM, it must be a REG or CONCAT, meaning they
   can't overlap unless they are the same because we never reuse that part
   of the stack frame used for locals for spilled pseudos.  */
   if ((!MEM_P (rtlx) || !MEM_P (rtly))  && ! rtx_equal_p (rtlx, rtly))
      return true;

   /* If we have MEMs referring to different address spaces (which can
   potentially overlap), we cannot easily tell from the addresses
   whether the references overlap.  */
   if (MEM_P (rtlx) && MEM_P (rtly)
   && mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,rtlx) != mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,rtly))
      return false;

   /* Get the base and offsets of both decls.  If either is a register, we
   know both are and are the same, so use that as the base.  The only
   we can avoid overlap is if we can deduce that they are nonoverlapping
   pieces of that decl, which is very rare.  */
   basex = MEM_P (rtlx) ? XEXP (rtlx, 0) : rtlx;
   basex = strip_offset_and_add (basex, &offsetx);

   basey = MEM_P (rtly) ? XEXP (rtly, 0) : rtly;
   basey = strip_offset_and_add (basey, &offsety);

   /* If the bases are different, we know they do not overlap if both
   are constants or if one is a constant and the other a pointer into the
   stack frame.  Otherwise a different base means we can't tell if they
   overlap or not.  */
   if (mtcs_alias_compare_base_decls/*!compare_base_decls*/(self,exprx, expry) == 0)
      return ((CONSTANT_P (basex) && CONSTANT_P (basey))
         || (CONSTANT_P (basex) && REG_P (basey)
         && REGNO_PTR_FRAME_P (REGNO (basey)))
         || (CONSTANT_P (basey) && REG_P (basex)
         && REGNO_PTR_FRAME_P (REGNO (basex))));

   /* Offset based disambiguation not appropriate for loop invariant */
   if (loop_invariant)
      return false;

   /* Offset based disambiguation is OK even if we do not know that the
   declarations are necessarily different
   (i.e. compare_base_decls (exprx, expry) == -1)  */

   sizex = (!MEM_P (rtlx) ? poly_int64 (mtcs_mode_get_size/*!GET_MODE_SIZE*/(mtcsMode,GET_MODE (rtlx)))
            : mtcs_rtl_is_mem_size_known_p/*!MEM_SIZE_KNOWN_P*/(mtcsRTL,rtlx) ? mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,rtlx)
            : -1);
   sizey = (!MEM_P (rtly) ? poly_int64 (mtcs_mode_get_size/*!GET_MODE_SIZE*/(mtcsMode,GET_MODE (rtly)))
            : mtcs_rtl_is_mem_size_known_p/*!MEM_SIZE_KNOWN_P*/(mtcsRTL,rtly) ? mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,rtly)
            : -1);

   /* If we have an offset for either memref, it can update the values computed
   above.  */
   if (moffsetx_known_p)
      offsetx += moffsetx, sizex -= moffsetx;
   if (moffsety_known_p)
      offsety += moffsety, sizey -= moffsety;

   /* If a memref has both a size and an offset, we can use the smaller size.
   We can't do this if the offset isn't known because we must view this
   memref as being anywhere inside the DECL's MEM.  */
   if (mtcs_rtl_is_mem_size_known_p/*!MEM_SIZE_KNOWN_P*/(mtcsRTL,x) && moffsetx_known_p)
      sizex = mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,x);
   if (mtcs_rtl_is_mem_size_known_p/*!MEM_SIZE_KNOWN_P*/(mtcsRTL,y) && moffsety_known_p)
      sizey = mtcs_rtl_get_mem_size/*!MEM_SIZE*/(mtcsRTL,y);

   return !ranges_maybe_overlap_p (offsetx, sizex, offsety, sizey);
}

/* Helper for true_dependence and canon_true_dependence.
   Checks for true dependence: X is read after store in MEM takes place.

   If MEM_CANONICALIZED is FALSE, then X_ADDR and MEM_ADDR should be
   NULL_RTX, and the canonical addresses of MEM and X are both computed
   here.  If MEM_CANONICALIZED, then MEM must be already canonicalized.

   If X_ADDR is non-NULL, it is used in preference of XEXP (x, 0).

   Returns true if there is a true dependence, false otherwise.  */

static bool true_dependence_1 (MtcsAlias *self,const_rtx mem, machine_mode mem_mode, rtx mem_addr,
         const_rtx x, rtx x_addr, bool mem_canonicalized)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsOptions *mtcsOptions=mtcs_target_get_options(mtcsTarget);
   MtcsOptionsItem *mtcsOptionsItem=mtcsOptions->global_options;

   rtx true_mem_addr;
   rtx base;
   int ret;

   gcc_checking_assert (mem_canonicalized ? (mem_addr != NULL_RTX): (mem_addr == NULL_RTX && x_addr == NULL_RTX));

   if (MEM_VOLATILE_P (x) && MEM_VOLATILE_P (mem))
      return true;

   /* (mem:BLK (scratch)) is a special mechanism to conflict with everything.
   This is used in epilogue deallocation functions, and in cselib.  */
   if (GET_MODE (x) == mtcsMode->modes.M_BLKmode && GET_CODE (XEXP (x, 0)) == SCRATCH)
      return true;
   if (GET_MODE (mem) == mtcsMode->modes.M_BLKmode && GET_CODE (XEXP (mem, 0)) == SCRATCH)
      return true;
   if (mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,x) == ALIAS_SET_MEMORY_BARRIER
   || mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem) == ALIAS_SET_MEMORY_BARRIER)
      return true;

   if (! x_addr)
      x_addr = XEXP (x, 0);
   x_addr = mtcs_alias_get_addr/*!get_addr*/(self,x_addr);

   if (! mem_addr) {
      mem_addr = XEXP (mem, 0);
      if (mem_mode == VOIDmode)
         mem_mode = GET_MODE (mem);
   }
   true_mem_addr = mtcs_alias_get_addr/*!get_addr*/(self,mem_addr);

   /* Read-only memory is by definition never modified, and therefore can't
   conflict with anything.  However, don't assume anything when AND
   addresses are involved and leave to the code below to determine
   dependence.  We don't expect to find read-only set on MEM, but
   stupid user tricks can produce them, so don't die.  */
   if (MEM_READONLY_P (x)  && GET_CODE (x_addr) != AND  && GET_CODE (true_mem_addr) != AND)
      return false;

   /* If we have MEMs referring to different address spaces (which can
   potentially overlap), we cannot easily tell from the addresses
   whether the references overlap.  */
   if (mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,mem)
         != mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,x))
      return true;

   base = find_base_term(self,x_addr);
   if (base && (GET_CODE (base) == LABEL_REF || (GET_CODE (base) == SYMBOL_REF  && CONSTANT_POOL_ADDRESS_P (base))))
      return false;

   rtx mem_base = find_base_term(self,true_mem_addr);
   if (! base_alias_check(self,x_addr, base, true_mem_addr, mem_base,GET_MODE (x), mem_mode))
      return false;

   x_addr = mtcs_alias_canon_rtx/*!canon_rtx*/(self,x_addr);
   if (!mem_canonicalized)
      mem_addr = mtcs_alias_canon_rtx/*!canon_rtx*/(self,true_mem_addr);

   if ((ret = memrefs_conflict_p(self,mtcs_mode_get_size/*!GET_MODE_SIZE*/(mtcsMode,mem_mode),
         mem_addr,SIZE_FOR_MODE (x), x_addr, 0)) != -1)
      return !!ret;
  // n_debug("mtcsalias.c true_dependence_1 flag_strict_aliasing:%d\n",mtcsOptionsItem->x_flag_strict_aliasing);
   /*
   {
      mtcs_print_rtl_single(stderr,x);
      fprintf(stderr, "MEM_ALIAS_SET(x) = %d\n",(int) MEM_ALIAS_SET(x));
      tree expr = (tree) MEM_EXPR(x);
      if (expr){
         aet_print_tree(expr);
          tree type = TREE_TYPE(expr);
          fprintf(stderr, "MEM_EXPR type = %p\n", (void *) type);
          if (type && TYPE_P(type))
            fprintf(stderr, "TYPE_ALIAS_SET = %d\n",(int) TYPE_ALIAS_SET(type));
      }

      fprintf(stderr, "mtcs alias_sets length = %u\n",self->alias_sets->length());
   }
   {
      mtcs_print_rtl_single(stderr,mem);
      fprintf(stderr, "MEM_ALIAS_SET(mem) wwww = %d\n",(int) MEM_ALIAS_SET(mem));
      tree expr = (tree) MEM_EXPR(mem);
      if (expr){
         aet_print_tree(expr);
          tree type = TREE_TYPE(expr);
          fprintf(stderr, "MEM_EXPR type www = %p\n", (void *) type);
          if (type && TYPE_P(type))
            fprintf(stderr, "TYPE_ALIAS_SET  www= %d\n",(int) TYPE_ALIAS_SET(type));
      }

      fprintf(stderr, "mtcs alias_sets lengthvvv = %u\n",self->alias_sets->length());
      if (expr && TREE_CODE (expr) == VAR_DECL)
        {
          tree type = TREE_TYPE (expr);
          tree canonical = TYPE_CANONICAL (type);

          //fprintf (stderr, "var = %s\n",IDENTIFIER_POINTER (DECL_NAME (expr)));

          fprintf (stderr, "type = %s, alias = %d\n",
                   get_tree_code_name (TREE_CODE (type)),
                   (int) TYPE_ALIAS_SET (type));

          fprintf (stderr, "type = %p\n", (void *) type);
          fprintf (stderr, "canonical = %p\n", (void *) canonical);

          if (canonical)
            fprintf (stderr, "canonical alias = %d\n",
                     (int) TYPE_ALIAS_SET (canonical));

          fprintf (stderr, "MEM alias = %d\n",
                   (int) MEM_ALIAS_SET (mem));
        }
   }
   */
   if (mems_in_disjoint_alias_sets_p(self,x, mem))
      return false;

   if (mtcs_alias_nonoverlapping_memrefs_p/*!nonoverlapping_memrefs_p*/(self,mem, x, false))
      return false;

   return rtx_refs_may_alias_p(self,x, mem, true);
}

/* True dependence: X is read after store in MEM takes place.  */
//原型 true_dependence rtl.h alias.cc
bool mtcs_alias_true_dependence (MtcsAlias *self,const_rtx mem, machine_mode mem_mode, const_rtx x)
{
   return true_dependence_1(self,mem, mem_mode, NULL_RTX,x, NULL_RTX, /*mem_canonicalized=*/false);
}

/* Canonical true dependence: X is read after store in MEM takes place.
   Variant of true_dependence which assumes MEM has already been
   canonicalized (hence we no longer do that here).
   The mem_addr argument has been added, since true_dependence_1 computed
   this value prior to canonicalizing.  */
//原型 canon_true_dependence rtl.h alias.cc
bool  mtcs_alias_canon_true_dependence (MtcsAlias *self,const_rtx mem, machine_mode mem_mode, rtx mem_addr,
             const_rtx x, rtx x_addr)
{
   return true_dependence_1(self,mem, mem_mode, mem_addr,x, x_addr, /*mem_canonicalized=*/true);
}

/* Returns true if a write to X might alias a previous read from
   (or, if WRITEP is true, a write to) MEM.
   If X_CANONCALIZED is true, then X_ADDR is the canonicalized address of X,
   and X_MODE the mode for that access.
   If MEM_CANONICALIZED is true, MEM is canonicalized.  */

static bool write_dependence_p (MtcsAlias *self,const_rtx mem,const_rtx x, machine_mode x_mode, rtx x_addr,
          bool mem_canonicalized, bool x_canonicalized, bool writep)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);

   rtx mem_addr;
   rtx true_mem_addr, true_x_addr;
   rtx base;
   int ret;

   gcc_checking_assert (x_canonicalized
      ? (x_addr != NULL_RTX && (x_mode != VOIDmode || GET_MODE (x) == VOIDmode))
      : (x_addr == NULL_RTX && x_mode == VOIDmode));

   if (MEM_VOLATILE_P (x) && MEM_VOLATILE_P (mem))
      return true;

   /* (mem:BLK (scratch)) is a special mechanism to conflict with everything.
   This is used in epilogue deallocation functions.  */
   if (GET_MODE (x) == mtcsMode->modes.M_BLKmode && GET_CODE (XEXP (x, 0)) == SCRATCH)
      return true;
   if (GET_MODE (mem) == mtcsMode->modes.M_BLKmode && GET_CODE (XEXP (mem, 0)) == SCRATCH)
      return true;
   if (mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,x) == ALIAS_SET_MEMORY_BARRIER
   || mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem) == ALIAS_SET_MEMORY_BARRIER)
      return true;

   if (!x_addr)
      x_addr = XEXP (x, 0);
   true_x_addr = mtcs_alias_get_addr/*!get_addr*/(self,x_addr);

   mem_addr = XEXP (mem, 0);
   true_mem_addr = mtcs_alias_get_addr/*!get_addr*/(self,mem_addr);

   /* A read from read-only memory can't conflict with read-write memory.
   Don't assume anything when AND addresses are involved and leave to
   the code below to determine dependence.  */
   if (!writep && MEM_READONLY_P (mem) && GET_CODE (true_x_addr) != AND && GET_CODE (true_mem_addr) != AND)
      return false;

   /* If we have MEMs referring to different address spaces (which can
   potentially overlap), we cannot easily tell from the addresses
   whether the references overlap.  */
   if (mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,mem) != mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,x))
      return true;

   base = find_base_term(self,true_mem_addr);
   if (! writep   && base && (GET_CODE (base) == LABEL_REF || (GET_CODE (base) == SYMBOL_REF  && CONSTANT_POOL_ADDRESS_P (base))))
      return false;

   rtx x_base = find_base_term(self,true_x_addr);
   if (! base_alias_check(self,true_x_addr, x_base, true_mem_addr, base, GET_MODE (x), GET_MODE (mem)))
   return false;

   if (!x_canonicalized){
      x_addr = mtcs_alias_canon_rtx/*!canon_rtx*/(self,true_x_addr);
      x_mode = GET_MODE (x);
   }
   if (!mem_canonicalized)
      mem_addr = mtcs_alias_canon_rtx/*!canon_rtx*/(self,true_mem_addr);

   if ((ret = memrefs_conflict_p(self,SIZE_FOR_MODE (mem), mem_addr,
            mtcs_mode_get_size/*!GET_MODE_SIZE*/(mtcsMode,x_mode), x_addr, 0)) != -1)
      return !!ret;

   if (mtcs_alias_nonoverlapping_memrefs_p/*!nonoverlapping_memrefs_p*/(self,x, mem, false))
      return false;

   return rtx_refs_may_alias_p(self,x, mem, false);
}

/* Anti dependence: X is written after read in MEM takes place.  */
//原型 anti_dependence rtl.h alias.cc
bool mtcs_alias_anti_dependence (MtcsAlias *self,const_rtx mem, const_rtx x)
{
   return write_dependence_p(self,mem, x, VOIDmode, NULL_RTX,
              /*mem_canonicalized=*/false,/*x_canonicalized*/false, /*writep=*/false);
}

/* Likewise, but we already have a canonicalized MEM, and X_ADDR for X.
   Also, consider X in X_MODE (which might be from an enclosing
   STRICT_LOW_PART / ZERO_EXTRACT).
   If MEM_CANONICALIZED is true, MEM is canonicalized.  */
//原型 canon_anti_dependence rtl.h alias.cc
bool mtcs_alias_canon_anti_dependence (MtcsAlias *self,const_rtx mem, bool mem_canonicalized,
             const_rtx x, machine_mode x_mode, rtx x_addr)
{
   return write_dependence_p(self,mem, x, x_mode, x_addr,
              mem_canonicalized, /*x_canonicalized=*/true,/*writep=*/false);
}

/* Output dependence: X is written after store in MEM takes place.  */
//原型 output_dependence rtl.h alias.cc
bool mtcs_alias_output_dependence (MtcsAlias *self,const_rtx mem, const_rtx x)
{
   return write_dependence_p(self,mem, x, VOIDmode, NULL_RTX,
              /*mem_canonicalized=*/false, /*x_canonicalized*/false, /*writep=*/true);
}

/* Likewise, but we already have a canonicalized MEM, and X_ADDR for X.
   Also, consider X in X_MODE (which might be from an enclosing
   STRICT_LOW_PART / ZERO_EXTRACT).
   If MEM_CANONICALIZED is true, MEM is canonicalized.  */
//原型 canon_output_dependence rtl.h alias.cc
bool mtcs_alias_canon_output_dependence (MtcsAlias *self,const_rtx mem, bool mem_canonicalized,
          const_rtx x, machine_mode x_mode, rtx x_addr)
{
   return write_dependence_p(self,mem, x, x_mode, x_addr,
              mem_canonicalized, /*x_canonicalized=*/true,/*writep=*/true);
}


/* Check whether X may be aliased with MEM.  Don't do offset-based
  memory disambiguation & TBAA.  */
//原型 may_alias_p rtl.h alias.cc
bool mtcs_alias_may_alias_p (MtcsAlias *self,const_rtx mem, const_rtx x)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);
   MtcsFunc *mtcsFunc=mtcs_target_get_func(mtcsTarget);

  rtx x_addr, mem_addr;

  if (MEM_VOLATILE_P (x) && MEM_VOLATILE_P (mem))
    return true;

  /* (mem:BLK (scratch)) is a special mechanism to conflict with everything.
     This is used in epilogue deallocation functions.  */
  if (GET_MODE (x) == mtcsMode->modes.M_BLKmode && GET_CODE (XEXP (x, 0)) == SCRATCH)
    return true;
  if (GET_MODE (mem) == mtcsMode->modes.M_BLKmode && GET_CODE (XEXP (mem, 0)) == SCRATCH)
    return true;
  if (mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,x) == ALIAS_SET_MEMORY_BARRIER
      || mtcs_rtl_get_mem_alias/*!MEM_ALIAS_SET*/(mtcsRTL,mem) == ALIAS_SET_MEMORY_BARRIER)
    return true;

  x_addr = XEXP (x, 0);
  x_addr = mtcs_alias_get_addr/*!get_addr*/(self,x_addr);

  mem_addr = XEXP (mem, 0);
  mem_addr = mtcs_alias_get_addr/*!get_addr*/(self,mem_addr);

  /* Read-only memory is by definition never modified, and therefore can't
     conflict with anything.  However, don't assume anything when AND
     addresses are involved and leave to the code below to determine
     dependence.  We don't expect to find read-only set on MEM, but
     stupid user tricks can produce them, so don't die.  */
  if (MEM_READONLY_P (x)  && GET_CODE (x_addr) != AND  && GET_CODE (mem_addr) != AND)
    return false;

  /* If we have MEMs referring to different address spaces (which can
     potentially overlap), we cannot easily tell from the addresses
     whether the references overlap.  */
  if (mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,mem) !=mtcs_rtl_get_mem_addr_space/*!MEM_ADDR_SPACE*/(mtcsRTL,x))
    return true;

  rtx x_base = find_base_term(self,x_addr);
  rtx mem_base = find_base_term(self,mem_addr);
  if (! base_alias_check(self,x_addr, x_base, mem_addr, mem_base, GET_MODE (x), GET_MODE (mem_addr)))
    return false;

  if (mtcs_alias_nonoverlapping_memrefs_p/*!nonoverlapping_memrefs_p*/(self,mem, x, true))
    return false;

  /* TBAA not valid for loop_invarint */
  return rtx_refs_may_alias_p(self,x, mem, false);
}

//原型 init_alias_target rtl.h alias.cc
void  mtcs_alias_init_alias_target (MtcsAlias *self)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);
   MtcsFunc *mtcsFunc=mtcs_target_get_func(mtcsTarget);

   int i;

   if (!self->arg_base_value)
      self->arg_base_value = gen_rtx_ADDRESS (VOIDmode, 0);

   memset (static_reg_base_value, 0, sizeof static_reg_base_value);
   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);

   for (i = 0; i < firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/; i++)
      /* Check whether this register can hold an incoming pointer
      argument.  FUNCTION_ARG_REGNO_P tests outgoing register
      numbers, so translate if necessary due to register windows.  */
      if (mtcs_func_is_function_arg_regno/*!FUNCTION_ARG_REGNO_P*/(mtcsFunc,OUTGOING_REGNO (i))
      && mtcsTarget/*!targetm.hard_regno_mode_ok*/->hard_regno_mode_ok(mtcsTarget,i, mtcs_mode_get_Pmode(mtcsMode)))
         static_reg_base_value[i] = self->arg_base_value;

   /* RTL code is required to be consistent about whether it uses the
   stack pointer, the frame pointer or the argument pointer to
   access a given area of the frame.  We can therefore use the
   base address to distinguish between the different areas.  */
   static_reg_base_value[mtcs_reg_get_stack_pointer_regnum/*!STACK_POINTER_REGNUM*/(mtcsReg)]
                         = unique_base_value(self,UNIQUE_BASE_VALUE_SP);
   static_reg_base_value[mtcs_reg_get_arg_pointer_regnum/*!ARG_POINTER_REGNUM*/(mtcsReg)]
                         = unique_base_value(self,UNIQUE_BASE_VALUE_ARGP);
   static_reg_base_value[mtcs_reg_get_frame_pointer_regnum/*!FRAME_POINTER_REGNUM*/(mtcsReg)]
                         = unique_base_value(self,UNIQUE_BASE_VALUE_FP);

   /* The above rules extend post-reload, with eliminations applying
   consistently to each of the three pointers.  Cope with cases in
   which the frame pointer is eliminated to the hard frame pointer
   rather than the stack pointer.  */
   if (!mtcs_reg_hard_frame_pointer_is_frame_pointer/*!HARD_FRAME_POINTER_IS_FRAME_POINTER*/(mtcsReg))
      static_reg_base_value[mtcs_reg_get_hard_frame_pointer_regnum/*!HARD_FRAME_POINTER_REGNUM*/(mtcsReg)]
                            = unique_base_value(self,UNIQUE_BASE_VALUE_HFP);
}

/* Set MEMORY_MODIFIED when X modifies DATA (that is assumed
   to be memory reference.  */
typedef struct _AliasData{
   const_rtx value;
   MtcsAlias *mtcsAlias;
   bool *memory_modified;
}AliasData;

static void memory_modified_1 (rtx x, const_rtx pat ATTRIBUTE_UNUSED, void *userData)
{
   AliasData *data=(AliasData *)userData;
   MtcsAlias *self=data->mtcsAlias;
   const_rtx y=data->value;
   if (MEM_P (x)){
      if (mtcs_alias_anti_dependence/*!anti_dependence*/(self,x,  y/*!(const_rtx)data*/)
            || mtcs_alias_output_dependence/*!output_dependence*/(self,x, y/*!(const_rtx)data*/))
         *data->memory_modified = true;
   }
}

/* Return true when INSN possibly modify memory contents of MEM
   (i.e. address can be modified).  */
//原型 memory_modified_in_insn_p rtl.h alias.cc
bool mtcs_alias_memory_modified_in_insn_p (MtcsAlias *self,const_rtx mem, const_rtx insn)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRtlanal *mtcsRtlanal=mtcs_target_get_rtlanal(mtcsTarget);

   if (!INSN_P (insn))
      return false;
   /* Conservatively assume all non-readonly MEMs might be modified in
   calls.  */
   if (CALL_P (insn))
      return true;
   bool memory_modified = false;
   AliasData userData={CONST_CAST_RTX(mem),self,&memory_modified};
   mtcs_rtlanal_note_stores/*!note_stores*/(mtcsRtlanal,as_a<const rtx_insn *> (insn),
         memory_modified_1,(void*)&userData/*!CONST_CAST_RTX(mem)*/);
   return memory_modified;
}

static void record_set_cb (rtx dest, const_rtx set, void *data ATTRIBUTE_UNUSED)
{
   MtcsAlias *self=(MtcsAlias *)data;
   record_set(self,dest,set,NULL);
}


/* Initialize the aliasing machinery.  Initialize the REG_KNOWN_VALUE
   array.  */
//原型 init_alias_analysis rtl.h alias.cc
void mtcs_alias_init_alias_analysis (MtcsAlias *self)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsRTL *mtcsRTL=mtcs_target_get_rtl(mtcsTarget);
   MtcsReg *mtcsReg=mtcs_target_get_reg(mtcsTarget);
   MtcsRtlanal *mtcsRtlanal=mtcs_target_get_rtlanal(mtcsTarget);
   MtcsFunc *mtcsFunc=mtcs_target_get_func(mtcsTarget);
   MtcsRtlData *mtcsRtlData=mtcs_func_get_rtl_data(mtcsFunc);

   int firstPseudoRegister = mtcs_reg_get_first_pseudo_register/*!FIRST_PSEUDO_REGISTER*/(mtcsReg);
   const bool frame_pointer_eliminated  = reload_completed
            && !mtcsRtlData->x_frame_pointer_needed/*!frame_pointer_needed*/
            && mtcsTarget/*!targetm.can_eliminate*/->can_eliminate(mtcsTarget,
                  mtcs_reg_get_frame_pointer_regnum/*!FRAME_POINTER_REGNUM*/(mtcsReg),
                  mtcs_reg_get_stack_pointer_regnum/*!STACK_POINTER_REGNUM*/(mtcsReg));

   unsigned int maxreg = mtcs_func_max_reg_num/*!max_reg_num*/(mtcsFunc);
   bool changed;
   int pass, i;
   unsigned int ui;
   rtx_insn *insn;
   rtx val;
   int rpo_cnt;
   int *rpo;


   vec_safe_grow_cleared (self->reg_known_value, maxreg - firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/,true);
   self->reg_known_equiv_p = sbitmap_alloc (maxreg - firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/);
   bitmap_clear (self->reg_known_equiv_p);

   /* If we have memory allocated from the previous run, use it.  */
   if (self->old_reg_base_value)
      self->reg_base_value = self->old_reg_base_value;

   if (self->reg_base_value)
      self->reg_base_value->truncate (0);

   vec_safe_grow_cleared (self->reg_base_value, maxreg, true);

   self->new_reg_base_value = XNEWVEC (rtx, maxreg);
   self->reg_seen = sbitmap_alloc (maxreg);

   /* The basic idea is that each pass through this loop will use the
   "constant" information from the previous pass to propagate alias
   information through another level of assignments.

   The propagation is done on the CFG in reverse post-order, to propagate
   things forward as far as possible in each iteration.

   This could get expensive if the assignment chains are long.  Maybe
   we should throttle the number of iterations, possibly based on
   the optimization level or flag_expensive_optimizations.

   We could propagate more information in the first pass by making use
   of DF_REG_DEF_COUNT to determine immediately that the alias information
   for a pseudo is "constant".

   A program with an uninitialized variable can cause an infinite loop
   here.  Instead of doing a full dataflow analysis to detect such problems
   we just cap the number of iterations for the loop.

   The state of the arrays for the set chain in question does not matter
   since the program has undefined behavior.  */

   rpo = XNEWVEC (int, n_basic_blocks_for_fn (cfun));
   rpo_cnt = pre_and_rev_post_order_compute (NULL, rpo, false);

   pass = 0;
   do{
      /* Assume nothing will change this iteration of the loop.  */
      changed = false;

      /* We want to assign the same IDs each iteration of this loop, so
      start counting from one each iteration of the loop.  */
      self->unique_id = 1;

      /* We're at the start of the function each iteration through the
      loop, so we're copying arguments.  */
      self->copying_arguments = true;

      /* Wipe the potential alias information clean for this pass.  */
      memset (self->new_reg_base_value, 0, maxreg * sizeof (rtx));

      /* Wipe the reg_seen array clean.  */
      bitmap_clear (self->reg_seen);

      /* Initialize the alias information for this pass.  */
      for (i = 0; i < firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/; i++)
         if (static_reg_base_value[i]
         /* Don't treat the hard frame pointer as special if we
         eliminated the frame pointer to the stack pointer.  */
         && !(i ==mtcs_reg_get_hard_frame_pointer_regnum/*!HARD_FRAME_POINTER_REGNUM*/(mtcsReg) && frame_pointer_eliminated)){
            self->new_reg_base_value[i] = static_reg_base_value[i];
            bitmap_set_bit (self->reg_seen, i);
         }

      /* Walk the insns adding values to the new_reg_base_value array.  */
      for (i = 0; i < rpo_cnt; i++){
         basic_block bb = BASIC_BLOCK_FOR_FN (cfun, rpo[i]);
         FOR_BB_INSNS (bb, insn){
            if (NONDEBUG_INSN_P (insn)){
               rtx note, set;

               /* Treat the hard frame pointer as special unless we
               eliminated the frame pointer to the stack pointer.  */
               if (!frame_pointer_eliminated  && mtcs_rtlanal_modified_in_p/*!modified_in_p*/(mtcsRtlanal,
                     mtcs_rtl_get_hard_frame_pointer_rtx/*!hard_frame_pointer_rtx*/(mtcsRTL), insn))
                  continue;

               /* If this insn has a noalias note, process it,  Otherwise,
               scan for sets.  A simple set will have no side effects
               which could change the base value of any other register.  */
               if (GET_CODE (PATTERN (insn)) == SET && REG_NOTES (insn) != 0  && find_reg_note (insn, REG_NOALIAS, NULL_RTX))
                  record_set(self,SET_DEST (PATTERN (insn)), NULL_RTX, NULL);
               else
                  mtcs_rtlanal_note_stores/*!note_stores*/(mtcsRtlanal,insn, record_set_cb, (void *)self/*!NULL*/);

               set = single_set (insn);

               if (set != 0   && REG_P (SET_DEST (set)) && REGNO (SET_DEST (set)) >= firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/){
                  unsigned int regno = REGNO (SET_DEST (set));
                  rtx src = SET_SRC (set);
                  rtx t;

                  note = find_reg_equal_equiv_note (insn);
                  if (note && REG_NOTE_KIND (note) == REG_EQUAL   && DF_REG_DEF_COUNT (regno) != 1)
                     note = NULL_RTX;

                  poly_int64 offset;
                  if (note != NULL_RTX
                  && GET_CODE (XEXP (note, 0)) != EXPR_LIST
                  && ! mtcs_rtlanal_rtx_varies_p/*!rtx_varies_p*/(mtcsRtlanal,XEXP (note, 0), 1)
                  && ! reg_overlap_mentioned_p (SET_DEST (set),XEXP (note, 0))){
                     set_reg_known_value(self,regno, XEXP (note, 0));
                     set_reg_known_equiv_p(self,regno,REG_NOTE_KIND (note) == REG_EQUIV);
                  }else if (DF_REG_DEF_COUNT (regno) == 1
                  && GET_CODE (src) == PLUS
                  && REG_P (XEXP (src, 0))
                  && (t = mtcs_alias_get_reg_known_value/*!get_reg_known_value*/(self,REGNO (XEXP (src, 0))))
                  && poly_int_rtx_p (XEXP (src, 1), &offset)){
                     t = mtcs_rtl_plus_constant/*!plus_constant*/(mtcsRTL,GET_MODE (src), t, offset);
                     set_reg_known_value(self,regno, t);
                     set_reg_known_equiv_p(self,regno, false);
                  }else if (DF_REG_DEF_COUNT (regno) == 1  && ! mtcs_rtlanal_rtx_varies_p/*!rtx_varies_p*/(mtcsRtlanal,src, 1)){
                     set_reg_known_value(self,regno, src);
                     set_reg_known_equiv_p(self,regno, false);
                  }
               }
            }else if (NOTE_P (insn)  && NOTE_KIND (insn) == NOTE_INSN_FUNCTION_BEG)
               self->copying_arguments = false;
         }
      }

      /* Now propagate values from new_reg_base_value to reg_base_value.  */
      gcc_assert (maxreg == (unsigned int)mtcs_func_max_reg_num/*!max_reg_num*/(mtcsFunc));

      for (ui = 0; ui < maxreg; ui++){
         if (self->new_reg_base_value[ui]
         && self->new_reg_base_value[ui] != (*self->reg_base_value)[ui]
         && ! rtx_equal_p (self->new_reg_base_value[ui], (*self->reg_base_value)[ui])){
            (*self->reg_base_value)[ui] = self->new_reg_base_value[ui];
            changed = true;
         }
      }
   }while (changed && ++pass < MAX_ALIAS_LOOP_PASSES);
   XDELETEVEC (rpo);

   /* Fill in the remaining entries.  */
   FOR_EACH_VEC_ELT (*self->reg_known_value, i, val){
      int regno = i + firstPseudoRegister/*!FIRST_PSEUDO_REGISTER*/;
      if (! val)
         set_reg_known_value(self,regno, mtcsRtlData->regno_reg_rtx/*!regno_reg_rtx*/[regno]);
   }

   /* Clean up.  */
   free (self->new_reg_base_value);
   self->new_reg_base_value = 0;
   sbitmap_free (self->reg_seen);
   self->reg_seen = 0;
}

/* Equate REG_BASE_VALUE (reg1) to REG_BASE_VALUE (reg2).
   Special API for var-tracking pass purposes.  */
//原型 vt_equate_reg_base_value rtl.h alias.cc
void mtcs_alias_vt_equate_reg_base_value (MtcsAlias *self,const_rtx reg1, const_rtx reg2)
{
  (*self->reg_base_value)[REGNO (reg1)] = REG_BASE_VALUE (reg2);
}

//原型 end_alias_analysis rtl.h alias.cc
void mtcs_alias_end_alias_analysis (MtcsAlias *self)
{
  self->old_reg_base_value = self->reg_base_value;
  vec_free (self->reg_known_value);
  sbitmap_free (self->reg_known_equiv_p);
}

//原型 dump_alias_stats_in_alias_c alias.h alias.cc
void mtcs_alias_dump_alias_stats_in_alias_c (MtcsAlias *self,FILE *s)
{
  fprintf (s, "  TBAA oracle: %llu disambiguations %llu queries\n"
         "               %llu are in alias set 0\n"
         "               %llu queries asked about the same object\n"
         "               %llu queries asked about the same alias set\n"
         "               %llu access volatile\n"
         "               %llu are dependent in the DAG\n"
         "               %llu are aritificially in conflict with void *\n",
      self->alias_stats.num_disambiguated,
      self->alias_stats.num_alias_zero + self->alias_stats.num_same_alias_set
      + self->alias_stats.num_same_objects + self->alias_stats.num_volatile
      + self->alias_stats.num_dag + self->alias_stats.num_disambiguated
      + self->alias_stats.num_universal,
      self->alias_stats.num_alias_zero, self->alias_stats.num_same_alias_set,
      self->alias_stats.num_same_objects, self->alias_stats.num_volatile,
      self->alias_stats.num_dag, self->alias_stats.num_universal);
}

///////////////////------------从 tree-ssa-alias.c移植--------------------
//原型 nonoverlapping_refs_since_match_p tree-ssa-alias.cc
static int nonoverlapping_refs_since_match_p (MtcsAlias *self,tree match1, tree ref1,
               tree match2, tree ref2, bool partial_overlap);
//原型 nonoverlapping_component_refs_p_1 tree-ssa-alias.cc
static int nonoverlapping_component_refs_p_1 (const_tree field1, const_tree field2);
//原型 nonoverlapping_component_refs_p tree-ssa-alias.cc
static bool nonoverlapping_component_refs_p (MtcsAlias *self,const_tree x, const_tree y);

/* MATCH1 and MATCH2 which are part of access path of REF1 and REF2
   respectively are either pointing to same address or are completely
   disjoint. If PARTIAL_OVERLAP is true, assume that outermost arrays may
   just partly overlap.

   Try to disambiguate using the access path starting from the match
   and return false if there is no conflict.

   Helper for aliasing_component_refs_p.  */
//原型  aliasing_matching_component_refs_p tree-ssa-alias.cc
static bool aliasing_matching_component_refs_p (MtcsAlias *self,tree match1, tree ref1,
                poly_int64 offset1, poly_int64 max_size1,
                tree match2, tree ref2,
                poly_int64 offset2, poly_int64 max_size2,
                bool partial_overlap)
{
   poly_int64 offadj, sztmp, msztmp;
   bool reverse;

   if (!partial_overlap){
      get_ref_base_and_extent (match2, &offadj, &sztmp, &msztmp, &reverse);
      offset2 -= offadj;
      get_ref_base_and_extent (match1, &offadj, &sztmp, &msztmp, &reverse);
      offset1 -= offadj;
      if (!ranges_maybe_overlap_p (offset1, max_size1, offset2, max_size2)){
         ++self->alias_stats.aliasing_component_refs_p_no_alias;
         return false;
      }
   }

   int cmp = nonoverlapping_refs_since_match_p(self,match1, ref1, match2, ref2,partial_overlap);
   if (cmp == 1 || (cmp == -1 && nonoverlapping_component_refs_p(self,ref1, ref2))){
      ++self->alias_stats.aliasing_component_refs_p_no_alias;
      return false;
   }
   ++self->alias_stats.aliasing_component_refs_p_may_alias;
   return true;
}
/* Return true if TYPE is a composite type (i.e. we may apply one of handled
   components on it).  */
//原型 type_has_components_p tree-ssa-alias.cc
static bool type_has_components_p (tree type)
{
   return AGGREGATE_TYPE_P (type) || VECTOR_TYPE_P (type)
            || TREE_CODE (type) == COMPLEX_TYPE;
}

/* S1 and S2 are TYPE_SIZE or DECL_SIZE.  Compare them:
   Return -1 if S1 < S2
   Return 1 if S1 > S2
   Return 0 if equal or incomparable.  */
//原型 compare_sizes tree-ssa-alias.cc
static int compare_sizes (tree s1, tree s2)
{
   if (!s1 || !s2)
      return 0;

   poly_uint64 size1;
   poly_uint64 size2;

   if (!poly_int_tree_p (s1, &size1) || !poly_int_tree_p (s2, &size2))
      return 0;
   if (known_lt (size1, size2))
      return -1;
   if (known_lt (size2, size1))
      return 1;
   return 0;
}


/* Compare TYPE1 and TYPE2 by its size.
   Return -1 if size of TYPE1 < size of TYPE2
   Return 1 if size of TYPE1 > size of TYPE2
   Return 0 if types are of equal sizes or we can not compare them.  */
//原型 compare_type_sizes tree-ssa-alias.cc
static int compare_type_sizes (tree type1, tree type2)
{
   /* Be conservative for arrays and vectors.  We want to support partial
   overlap on int[3] and int[3] as tested in gcc.dg/torture/alias-2.c.  */
   while (TREE_CODE (type1) == ARRAY_TYPE || VECTOR_TYPE_P (type1))
      type1 = TREE_TYPE (type1);
   while (TREE_CODE (type2) == ARRAY_TYPE || VECTOR_TYPE_P (type2))
      type2 = TREE_TYPE (type2);
   return compare_sizes (TYPE_SIZE (type1), TYPE_SIZE (type2));
}

/* Return 1 if TYPE1 and TYPE2 are to be considered equivalent for the
   purpose of TBAA.  Return 0 if they are distinct and -1 if we cannot
   decide.  */
//原型 same_type_for_tbaa tree-ssa-alias.cc
static inline int same_type_for_tbaa (MtcsAlias *self,tree type1, tree type2)
{
   type1 = TYPE_MAIN_VARIANT (type1);
   type2 = TYPE_MAIN_VARIANT (type2);

   /* Handle the most common case first.  */
   if (type1 == type2)
      return 1;

   /* If we would have to do structural comparison bail out.  */
   if (TYPE_STRUCTURAL_EQUALITY_P (type1) || TYPE_STRUCTURAL_EQUALITY_P (type2))
      return -1;

   /* Compare the canonical types.  */
   if (TYPE_CANONICAL (type1) == TYPE_CANONICAL (type2))
      return 1;

   /* ??? Array types are not properly unified in all cases as we have
   spurious changes in the index types for example.  Removing this
   causes all sorts of problems with the Fortran frontend.  */
   if (TREE_CODE (type1) == ARRAY_TYPE  && TREE_CODE (type2) == ARRAY_TYPE)
      return -1;

   /* ??? In Ada, an lvalue of an unconstrained type can be used to access an
   object of one of its constrained subtypes, e.g. when a function with an
   unconstrained parameter passed by reference is called on an object and
   inlined.  But, even in the case of a fixed size, type and subtypes are
   not equivalent enough as to share the same TYPE_CANONICAL, since this
   would mean that conversions between them are useless, whereas they are
   not (e.g. type and subtypes can have different modes).  So, in the end,
   they are only guaranteed to have the same alias set.  */
   alias_set_type set1 = mtcs_alias_get_alias_set/*!get_alias_set*/(self,type1);
   alias_set_type set2 = mtcs_alias_get_alias_set/*!get_alias_set*/(self,type2);
   if (set1 == set2)
      return -1;

   /* Pointers to void are considered compatible with all other pointers,
   so for two pointers see what the alias set resolution thinks.  */
   if (POINTER_TYPE_P (type1)
   && POINTER_TYPE_P (type2)
   && mtcs_alias_alias_sets_conflict_p/*!alias_sets_conflict_p*/(self,set1, set2))
      return -1;

   /* The types are known to be not equal.  */
   return 0;
}


/* Consider access path1 base1....ref1 and access path2 base2...ref2.
   Return true if they can be composed to single access path
   base1...ref1...base2...ref2.

   REF_TYPE1 if type of REF1.  END_STRUCT_PAST_END1 is true if there is
   a trailing array access after REF1 in the non-TBAA part of the access.
   REF1_ALIAS_SET is the alias set of REF1.

   BASE_TYPE2 is type of base2.  END_STRUCT_REF2 is non-NULL if there is
   a trailing array access in the TBAA part of access path2.
   BASE2_ALIAS_SET is the alias set of base2.  */
//原型 access_path_may_continue_p tree-ssa-alias.cc
static bool access_path_may_continue_p (MtcsAlias *self,tree ref_type1, bool end_struct_past_end1,
             alias_set_type ref1_alias_set,
             tree base_type2, tree end_struct_ref2,
             alias_set_type base2_alias_set)
{
   /* Access path can not continue past types with no components.  */
   if (!type_has_components_p (ref_type1))
      return false;

   /* If first access path ends by too small type to hold base of
   the second access path, typically paths can not continue.

   Punt if end_struct_past_end1 is true.  We want to support arbitrary
   type puning past first COMPONENT_REF to union because redundant store
   elimination depends on this, see PR92152.  For this reason we can not
   check size of the reference because types may partially overlap.  */
   if (!end_struct_past_end1){
      if (compare_type_sizes (ref_type1, base_type2) < 0)
         return false;
      /* If the path2 contains trailing array access we can strenghten the check
      to verify that also the size of element of the trailing array fits.
      In fact we could check for offset + type_size, but we do not track
      offsets and this is quite side case.  */
      if (end_struct_ref2 && compare_type_sizes (ref_type1, TREE_TYPE (end_struct_ref2)) < 0)
         return false;
   }
   return (base2_alias_set == ref1_alias_set
            || mtcs_alias_alias_set_subset_of/*!alias_set_subset_of*/(self,base2_alias_set, ref1_alias_set));
}

/* FIELD1 and FIELD2 are two fields of component refs.  We assume
   that bases of both component refs are either equivalent or nonoverlapping.
   We do not assume that the containers of FIELD1 and FIELD2 are of the
   same type or size.

   Return 0 in case the base address of component_refs are same then
   FIELD1 and FIELD2 have same address. Note that FIELD1 and FIELD2
   may not be of same type or size.

   Return 1 if FIELD1 and FIELD2 are non-overlapping.

   Return -1 otherwise.

   Main difference between 0 and -1 is to let
   nonoverlapping_component_refs_since_match_p discover the semantically
   equivalent part of the access path.

   Note that this function is used even with -fno-strict-aliasing
   and makes use of no TBAA assumptions.  */
//原型 nonoverlapping_component_refs_p_1 tree-ssa-alias.cc
static int nonoverlapping_component_refs_p_1 (const_tree field1, const_tree field2)
{
   /* If both fields are of the same type, we could save hard work of
   comparing offsets.  */
   tree type1 = DECL_CONTEXT (field1);
   tree type2 = DECL_CONTEXT (field2);

   if (TREE_CODE (type1) == RECORD_TYPE  && DECL_BIT_FIELD_REPRESENTATIVE (field1))
      field1 = DECL_BIT_FIELD_REPRESENTATIVE (field1);
   if (TREE_CODE (type2) == RECORD_TYPE  && DECL_BIT_FIELD_REPRESENTATIVE (field2))
      field2 = DECL_BIT_FIELD_REPRESENTATIVE (field2);

   /* ??? Bitfields can overlap at RTL level so punt on them.
   FIXME: RTL expansion should be fixed by adjusting the access path
   when producing MEM_ATTRs for MEMs which are wider than
   the bitfields similarly as done in set_mem_attrs_minus_bitpos.  */
   if (DECL_BIT_FIELD (field1) && DECL_BIT_FIELD (field2))
      return -1;

   /* Assume that different FIELD_DECLs never overlap within a RECORD_TYPE.  */
   if (type1 == type2 && TREE_CODE (type1) == RECORD_TYPE)
      return field1 != field2;

   /* In common case the offsets and bit offsets will be the same.
   However if frontends do not agree on the alignment, they may be
   different even if they actually represent same address.
   Try the common case first and if that fails calcualte the
   actual bit offset.  */
   if (tree_int_cst_equal (DECL_FIELD_OFFSET (field1), DECL_FIELD_OFFSET (field2))
   && tree_int_cst_equal (DECL_FIELD_BIT_OFFSET (field1),DECL_FIELD_BIT_OFFSET (field2)))
      return 0;

   /* Note that it may be possible to use component_ref_field_offset
   which would provide offsets as trees. However constructing and folding
   trees is expensive and does not seem to be worth the compile time
   cost.  */

   poly_uint64 offset1, offset2;
   poly_uint64 bit_offset1, bit_offset2;

   if (poly_int_tree_p (DECL_FIELD_OFFSET (field1), &offset1)
   && poly_int_tree_p (DECL_FIELD_OFFSET (field2), &offset2)
   && poly_int_tree_p (DECL_FIELD_BIT_OFFSET (field1), &bit_offset1)
   && poly_int_tree_p (DECL_FIELD_BIT_OFFSET (field2), &bit_offset2)){
      offset1 = (offset1 << LOG2_BITS_PER_UNIT) + bit_offset1;
      offset2 = (offset2 << LOG2_BITS_PER_UNIT) + bit_offset2;

      if (known_eq (offset1, offset2))
         return 0;

      poly_uint64 size1, size2;

      if (poly_int_tree_p (DECL_SIZE (field1), &size1)
      && poly_int_tree_p (DECL_SIZE (field2), &size2)
      && !ranges_maybe_overlap_p (offset1, size1, offset2, size2))
         return 1;
   }
   /* Resort to slower overlap checking by looking for matching types in
   the middle of access path.  */
   return -1;
}


/* Return TYPE_UID which can be used to match record types we consider
   same for TBAA purposes.  */
//原型 ncr_type_uid tree-ssa-alias.cc
static inline int ncr_type_uid (const_tree field)
{
   /* ??? We cannot simply use the type of operand #0 of the refs here
   as the Fortran compiler smuggles type punning into COMPONENT_REFs
   for common blocks instead of using unions like everyone else.  */
   tree type = DECL_FIELD_CONTEXT (field);
   /* With LTO types considered same_type_for_tbaa_p
   from different translation unit may not have same
   main variant.  They however have same TYPE_CANONICAL.  */
   if (TYPE_CANONICAL (type))
      return TYPE_UID (TYPE_CANONICAL (type));
   return TYPE_UID (type);
}

/* qsort compare function to sort FIELD_DECLs after their
   DECL_FIELD_CONTEXT TYPE_UID.  */
//原型 ncr_compar tree-ssa-alias.cc
static inline int ncr_compar (const void *field1_, const void *field2_)
{
   const_tree field1 = *(const_tree *) const_cast <void *>(field1_);
   const_tree field2 = *(const_tree *) const_cast <void *>(field2_);
   unsigned int uid1 = ncr_type_uid (field1);
   unsigned int uid2 = ncr_type_uid (field2);

   if (uid1 < uid2)
      return -1;
   else if (uid1 > uid2)
      return 1;
   return 0;
}

/* Return true if we can determine that the fields referenced cannot
   overlap for any pair of objects.  This relies on TBAA.  */
//原型 nonoverlapping_component_refs_p tree-ssa-alias.cc
static bool nonoverlapping_component_refs_p (MtcsAlias *self,const_tree x, const_tree y)
{
   /* Early return if we have nothing to do.

   Do not consider this as may-alias for stats - it is more useful
   to have information how many disambiguations happened provided that
   the query was meaningful.  */
   if (!flag_strict_aliasing
   || !x || !y
   || !handled_component_p (x)
   || !handled_component_p (y))
      return false;

   auto_vec<const_tree, 16> fieldsx;
   while (handled_component_p (x)){
      if (TREE_CODE (x) == COMPONENT_REF){
         tree field = TREE_OPERAND (x, 1);
         tree type = DECL_FIELD_CONTEXT (field);
         if (TREE_CODE (type) == RECORD_TYPE)
            fieldsx.safe_push (field);
      }else if (mtcs_alias_ends_tbaa_access_path_p/*!ends_tbaa_access_path_p*/(self,x))
         fieldsx.truncate (0);
      x = TREE_OPERAND (x, 0);
   }
   if (fieldsx.length () == 0)
      return false;
   auto_vec<const_tree, 16> fieldsy;
   while (handled_component_p (y)){
      if (TREE_CODE (y) == COMPONENT_REF){
         tree field = TREE_OPERAND (y, 1);
         tree type = DECL_FIELD_CONTEXT (field);
         if (TREE_CODE (type) == RECORD_TYPE)
            fieldsy.safe_push (TREE_OPERAND (y, 1));
      }else if (mtcs_alias_ends_tbaa_access_path_p/*!ends_tbaa_access_path_p*/(self,y))
         fieldsy.truncate (0);
      y = TREE_OPERAND (y, 0);
   }
   if (fieldsy.length () == 0){
      ++self->alias_stats.nonoverlapping_component_refs_p_may_alias;
      return false;
   }

   /* Most common case first.  */
   if (fieldsx.length () == 1 && fieldsy.length () == 1){
      if (same_type_for_tbaa(self,DECL_FIELD_CONTEXT (fieldsx[0]), DECL_FIELD_CONTEXT (fieldsy[0])) == 1
      && nonoverlapping_component_refs_p_1 (fieldsx[0], fieldsy[0]) == 1){
         ++self->alias_stats.nonoverlapping_component_refs_p_no_alias;
         return true;
      }else{
         ++self->alias_stats.nonoverlapping_component_refs_p_may_alias;
         return false;
      }
   }

   if (fieldsx.length () == 2){
      if (ncr_compar (&fieldsx[0], &fieldsx[1]) == 1)
         std::swap (fieldsx[0], fieldsx[1]);
   }else
      fieldsx.qsort (ncr_compar);

   if (fieldsy.length () == 2){
      if (ncr_compar (&fieldsy[0], &fieldsy[1]) == 1)
         std::swap (fieldsy[0], fieldsy[1]);
   }else
      fieldsy.qsort (ncr_compar);

   unsigned i = 0, j = 0;
   do{
      const_tree fieldx = fieldsx[i];
      const_tree fieldy = fieldsy[j];

      /* We're left with accessing different fields of a structure,
      no possible overlap.  */
      if (same_type_for_tbaa(self,DECL_FIELD_CONTEXT (fieldx), DECL_FIELD_CONTEXT (fieldy)) == 1
      && nonoverlapping_component_refs_p_1 (fieldx, fieldy) == 1){
         ++self->alias_stats.nonoverlapping_component_refs_p_no_alias;
         return true;
      }

      if (ncr_type_uid (fieldx) < ncr_type_uid (fieldy)){
         i++;
         if (i == fieldsx.length ())
            break;
      }else{
         j++;
         if (j == fieldsy.length ())
            break;
      }
   }while (1);

   ++self->alias_stats.nonoverlapping_component_refs_p_may_alias;
   return false;
}

/* Return true if dereferencing PTR may alias DECL.
   The caller is responsible for applying TBAA to see if PTR
   may access DECL at all.  */
//原型 ptr_deref_may_alias_decl_p tree-ssa-alias.cc
static bool ptr_deref_may_alias_decl_p (MtcsAlias *self,tree ptr, tree decl)
{
   struct ptr_info_def *pi;

   /* Conversions are irrelevant for points-to information and
   data-dependence analysis can feed us those.  */
   STRIP_NOPS (ptr);

   /* Anything we do not explicilty handle aliases.  */
   if ((TREE_CODE (ptr) != SSA_NAME
   && TREE_CODE (ptr) != ADDR_EXPR
   && TREE_CODE (ptr) != POINTER_PLUS_EXPR)
   || !POINTER_TYPE_P (TREE_TYPE (ptr))
   || (!VAR_P (decl)
   && TREE_CODE (decl) != PARM_DECL
   && TREE_CODE (decl) != RESULT_DECL))
   return true;

   /* Disregard pointer offsetting.  */
   if (TREE_CODE (ptr) == POINTER_PLUS_EXPR){
      do{
         ptr = TREE_OPERAND (ptr, 0);
      }while (TREE_CODE (ptr) == POINTER_PLUS_EXPR);
      return ptr_deref_may_alias_decl_p(self,ptr, decl);
   }

   /* ADDR_EXPR pointers either just offset another pointer or directly
   specify the pointed-to set.  */
   if (TREE_CODE (ptr) == ADDR_EXPR){
      tree base = get_base_address (TREE_OPERAND (ptr, 0));
      if (base && (TREE_CODE (base) == MEM_REF || TREE_CODE (base) == TARGET_MEM_REF))
         ptr = TREE_OPERAND (base, 0);
      else if (base  && DECL_P (base))
         return mtcs_alias_compare_base_decls/*!compare_base_decls*/(self,base, decl) != 0;
      else if (base  && CONSTANT_CLASS_P (base))
         return false;
      else
         return true;
   }

   /* Non-aliased variables cannot be pointed to.  */
   if (!may_be_aliased (decl))
      return false;

   /* From here we require a SSA name pointer.  Anything else aliases.  */
   if (TREE_CODE (ptr) != SSA_NAME || !POINTER_TYPE_P (TREE_TYPE (ptr)))
      return true;

   /* If we do not have useful points-to information for this pointer
   we cannot disambiguate anything else.  */
   pi = SSA_NAME_PTR_INFO (ptr);
   if (!pi)
      return true;

   return pt_solution_includes (&pi->pt, decl);
}

/* Return true if REF is reference to zero sized trailing array. I.e.
   struct foo {int bar; int array[0];} *fooptr;
   fooptr->array.  */
static bool component_ref_to_zero_sized_trailing_array_p (tree ref)
{
   return (TREE_CODE (ref) == COMPONENT_REF
            && TREE_CODE (TREE_TYPE (TREE_OPERAND (ref, 1))) == ARRAY_TYPE
            && (!TYPE_SIZE (TREE_TYPE (TREE_OPERAND (ref, 1)))
            || integer_zerop (TYPE_SIZE (TREE_TYPE (TREE_OPERAND (ref, 1)))))
            && array_ref_flexible_size_p (ref));
}


/* Return low bound of array. Do not produce new trees
   and thus do not care about particular type of integer constant
   and placeholder exprs.  */
//原型 cheap_array_ref_low_bound tree-ssa-alias.cc
static tree cheap_array_ref_low_bound (tree ref)
{
   tree domain_type = TYPE_DOMAIN (TREE_TYPE (TREE_OPERAND (ref, 0)));
   /* Avoid expensive array_ref_low_bound.
   low bound is either stored in operand2, or it is TYPE_MIN_VALUE of domain
   type or it is zero.  */
   if (TREE_OPERAND (ref, 2))
      return TREE_OPERAND (ref, 2);
   else if (domain_type && TYPE_MIN_VALUE (domain_type))
      return TYPE_MIN_VALUE (domain_type);
   else
      return integer_zero_node;
}

/* REF1 and REF2 are ARRAY_REFs with either same base address or which are
   completely disjoint.

   Return 1 if the refs are non-overlapping.
   Return 0 if they are possibly overlapping but if so the overlap again
   starts on the same address.
   Return -1 otherwise.  */
//原型 nonoverlapping_array_refs_p tree-ssa-alias.cc
static int nonoverlapping_array_refs_p (tree ref1, tree ref2)
{
   tree index1 = TREE_OPERAND (ref1, 1);
   tree index2 = TREE_OPERAND (ref2, 1);
   tree low_bound1 = cheap_array_ref_low_bound (ref1);
   tree low_bound2 = cheap_array_ref_low_bound (ref2);

   /* Handle zero offsets first: we do not need to match type size in this
   case.  */
   if (operand_equal_p (index1, low_bound1, 0) && operand_equal_p (index2, low_bound2, 0))
      return 0;

   /* If type sizes are different, give up.

   Avoid expensive array_ref_element_size.
   If operand 3 is present it denotes size in the alignmnet units.
   Otherwise size is TYPE_SIZE of the element type.
   Handle only common cases where types are of the same "kind".  */
   if ((TREE_OPERAND (ref1, 3) == NULL) != (TREE_OPERAND (ref2, 3) == NULL))
   return -1;

   tree elmt_type1 = TREE_TYPE (TREE_TYPE (TREE_OPERAND (ref1, 0)));
   tree elmt_type2 = TREE_TYPE (TREE_TYPE (TREE_OPERAND (ref2, 0)));

   if (TREE_OPERAND (ref1, 3)){
      if (TYPE_ALIGN (elmt_type1) != TYPE_ALIGN (elmt_type2)
      || !operand_equal_p (TREE_OPERAND (ref1, 3),TREE_OPERAND (ref2, 3), 0))
         return -1;
   }else{
      if (!operand_equal_p (TYPE_SIZE_UNIT (elmt_type1),TYPE_SIZE_UNIT (elmt_type2), 0))
         return -1;
   }

   /* Since we know that type sizes are the same, there is no need to return
   -1 after this point. Partial overlap can not be introduced.  */

   /* We may need to fold trees in this case.
   TODO: Handle integer constant case at least.  */
   if (!operand_equal_p (low_bound1, low_bound2, 0))
      return 0;

   if (TREE_CODE (index1) == INTEGER_CST && TREE_CODE (index2) == INTEGER_CST){
      if (tree_int_cst_equal (index1, index2))
         return 0;
      return 1;
   }
   /* TODO: We can use VRP to further disambiguate here. */
   return 0;
}

/* Worker for aliasing_component_refs_p. Most parameters match parameters of
   aliasing_component_refs_p.

   Walk access path REF2 and try to find type matching TYPE1
   (which is a start of possibly aliasing access path REF1).
   If match is found, try to disambiguate.

   Return 0 for sucessful disambiguation.
   Return 1 if match was found but disambiguation failed
   Return -1 if there is no match.
   In this case MAYBE_MATCH is set to 0 if there is no type matching TYPE1
   in access patch REF2 and -1 if we are not sure.  */
//原型 aliasing_component_refs_walk tree-ssa-alias.cc
static int aliasing_component_refs_walk (MtcsAlias *self,tree ref1, tree type1, tree base1,
               poly_int64 offset1, poly_int64 max_size1,
               tree end_struct_ref1,
               tree ref2, tree base2,
               poly_int64 offset2, poly_int64 max_size2,
               bool *maybe_match)
{
   tree ref = ref2;
   int same_p = 0;

   while (true){
      /* We walk from inner type to the outer types. If type we see is
      already too large to be part of type1, terminate the search.  */
      int cmp = compare_type_sizes (type1, TREE_TYPE (ref));

      if (cmp < 0  && (!end_struct_ref1 || compare_type_sizes (TREE_TYPE (end_struct_ref1), TREE_TYPE (ref)) < 0))
         break;
      /* If types may be of same size, see if we can decide about their
      equality.  */
      if (cmp == 0){
         same_p = same_type_for_tbaa(self,TREE_TYPE (ref), type1);
         if (same_p == 1)
            break;
         /* In case we can't decide whether types are same try to
         continue looking for the exact match.
         Remember however that we possibly saw a match
         to bypass the access path continuations tests we do later.  */
         if (same_p == -1)
            *maybe_match = true;
      }
      if (!handled_component_p (ref))
         break;
      ref = TREE_OPERAND (ref, 0);
   }
   if (same_p == 1){
      bool partial_overlap = false;

      /* We assume that arrays can overlap by multiple of their elements
      size as tested in gcc.dg/torture/alias-2.c.
      This partial overlap happen only when both arrays are bases of
      the access and not contained within another component ref.
      To be safe we also assume partial overlap for VLAs. */
      if (TREE_CODE (TREE_TYPE (base1)) == ARRAY_TYPE
      && (!TYPE_SIZE (TREE_TYPE (base1))
      || TREE_CODE (TYPE_SIZE (TREE_TYPE (base1))) != INTEGER_CST
      || ref == base2)){
         /* Setting maybe_match to true triggers
         nonoverlapping_component_refs_p test later that still may do
         useful disambiguation.  */
         *maybe_match = true;
         partial_overlap = true;
      }
      return aliasing_matching_component_refs_p(self,base1, ref1,
                                 offset1, max_size1,
                                 ref, ref2,
                                 offset2, max_size2,
                                 partial_overlap);
   }
   return -1;
}


/* Determine if the two component references REF1 and REF2 which are
   based on access types TYPE1 and TYPE2 and of which at least one is based
   on an indirect reference may alias.
   REF1_ALIAS_SET, BASE1_ALIAS_SET, REF2_ALIAS_SET and BASE2_ALIAS_SET
   are the respective alias sets.  */
//原型 aliasing_component_refs_p tree-ssa-alias.cc
static bool aliasing_component_refs_p (MtcsAlias *self,tree ref1,
            alias_set_type ref1_alias_set,
            alias_set_type base1_alias_set,
            poly_int64 offset1, poly_int64 max_size1,
            tree ref2,
            alias_set_type ref2_alias_set,
            alias_set_type base2_alias_set,
            poly_int64 offset2, poly_int64 max_size2)
{
   /* If one reference is a component references through pointers try to find a
   common base and apply offset based disambiguation.  This handles
   for example
   struct A { int i; int j; } *q;
   struct B { struct A a; int k; } *p;
   disambiguating q->i and p->a.j.  */
   tree base1, base2;
   tree type1, type2;
   bool maybe_match = false;
   tree end_struct_ref1 = NULL, end_struct_ref2 = NULL;
   bool end_struct_past_end1 = false;
   bool end_struct_past_end2 = false;

   /* Choose bases and base types to search for.
   The access path is as follows:
   base....end_of_tbaa_ref...actual_ref
   At one place in the access path may be a reference to zero sized or
   trailing array.

   We generally discard the segment after end_of_tbaa_ref however
   we need to be careful in case it contains zero sized or trailing array.
   These may happen after reference to union and in this case we need to
   not disambiguate type puning scenarios.

   We set:
   base1 to point to base

   ref1 to point to end_of_tbaa_ref

   end_struct_ref1 to point the trailing reference (if it exists
   in range base....end_of_tbaa_ref

   end_struct_past_end1 is true if this trailing reference occurs in
   end_of_tbaa_ref...actual_ref.  */
   base1 = ref1;
   while (handled_component_p (base1)){
      /* Generally access paths are monotous in the size of object. The
      exception are trailing arrays of structures. I.e.
      struct a {int array[0];};
      or
      struct a {int array1[0]; int array[];};
      Such struct has size 0 but accesses to a.array may have non-zero size.
      In this case the size of TREE_TYPE (base1) is smaller than
      size of TREE_TYPE (TREE_OPERAND (base1, 0)).

      Because we compare sizes of arrays just by sizes of their elements,
      we only need to care about zero sized array fields here.  */
      if (component_ref_to_zero_sized_trailing_array_p (base1)){
         gcc_checking_assert (!end_struct_ref1);
         end_struct_ref1 = base1;
      }
      if (mtcs_alias_ends_tbaa_access_path_p/*!ends_tbaa_access_path_p*/(self,base1)){
         ref1 = TREE_OPERAND (base1, 0);
         if (end_struct_ref1){
            end_struct_past_end1 = true;
            end_struct_ref1 = NULL;
         }
      }
      base1 = TREE_OPERAND (base1, 0);
   }
   type1 = TREE_TYPE (base1);
   base2 = ref2;
   while (handled_component_p (base2)){
      if (component_ref_to_zero_sized_trailing_array_p (base2)){
         gcc_checking_assert (!end_struct_ref2);
         end_struct_ref2 = base2;
      }
      if (mtcs_alias_ends_tbaa_access_path_p/*!ends_tbaa_access_path_p*/(self,base2)){
         ref2 = TREE_OPERAND (base2, 0);
         if (end_struct_ref2){
            end_struct_past_end2 = true;
            end_struct_ref2 = NULL;
         }
      }
      base2 = TREE_OPERAND (base2, 0);
   }
   type2 = TREE_TYPE (base2);

   /* Now search for the type1 in the access path of ref2.  This
   would be a common base for doing offset based disambiguation on.
   This however only makes sense if type2 is big enough to hold type1.  */
   int cmp_outer = compare_type_sizes (type2, type1);

   /* If type2 is big enough to contain type1 walk its access path.
   We also need to care of arrays at the end of structs that may extend
   beyond the end of structure.  If this occurs in the TBAA part of the
   access path, we need to consider the increased type as well.  */
   if (cmp_outer >= 0  || (end_struct_ref2
   && compare_type_sizes (TREE_TYPE (end_struct_ref2), type1) >= 0)){
      int res = aliasing_component_refs_walk(self,ref1, type1, base1,
                                                offset1, max_size1,
                                                end_struct_ref1,
                                                ref2, base2, offset2, max_size2,
                                                &maybe_match);
      if (res != -1)
         return res;
   }

   /* If we didn't find a common base, try the other way around.  */
   if (cmp_outer <= 0 || (end_struct_ref1 && compare_type_sizes (TREE_TYPE (end_struct_ref1), type2) <= 0)){
      int res = aliasing_component_refs_walk(self,ref2, type2, base2,
                                                offset2, max_size2,
                                                end_struct_ref2,
                                                ref1, base1, offset1, max_size1,
                                                &maybe_match);
      if (res != -1)
         return res;
   }

   /* In the following code we make an assumption that the types in access
   paths do not overlap and thus accesses alias only if one path can be
   continuation of another.  If we was not able to decide about equivalence,
   we need to give up.  */
   if (maybe_match){
      if (!nonoverlapping_component_refs_p(self,ref1, ref2)){
         ++self->alias_stats.aliasing_component_refs_p_may_alias;
         return true;
      }
      ++self->alias_stats.aliasing_component_refs_p_no_alias;
      return false;
   }

   if (access_path_may_continue_p(self,TREE_TYPE (ref1), end_struct_past_end1,
                                    ref1_alias_set,
                                    type2, end_struct_ref2,
                                    base2_alias_set)
      || access_path_may_continue_p(self,TREE_TYPE (ref2), end_struct_past_end2,
                                    ref2_alias_set,
                                    type1, end_struct_ref1,
                                    base1_alias_set)){
      ++self->alias_stats.aliasing_component_refs_p_may_alias;
      return true;
   }
   ++self->alias_stats.aliasing_component_refs_p_no_alias;
   return false;
}


/* Try to disambiguate REF1 and REF2 under the assumption that MATCH1 and
   MATCH2 either point to the same address or are disjoint.
   MATCH1 and MATCH2 are assumed to be ref in the access path of REF1 and REF2
   respectively or NULL in the case we established equivalence of bases.
   If PARTIAL_OVERLAP is true assume that the toplevel arrays may actually
   overlap by exact multiply of their element size.

   This test works by matching the initial segment of the access path
   and does not rely on TBAA thus is safe for !flag_strict_aliasing if
   match was determined without use of TBAA oracle.

   Return 1 if we can determine that component references REF1 and REF2,
   that are within a common DECL, cannot overlap.

   Return 0 if paths are same and thus there is nothing to disambiguate more
   (i.e. there is must alias assuming there is must alias between MATCH1 and
   MATCH2)

   Return -1 if we can not determine 0 or 1 - this happens when we met
   non-matching types was met in the path.
   In this case it may make sense to continue by other disambiguation
   oracles.  */
//原型 nonoverlapping_refs_since_match_p tree-ssa-alias.cc
static int nonoverlapping_refs_since_match_p (MtcsAlias *self,tree match1, tree ref1,
               tree match2, tree ref2, bool partial_overlap)
{
   int ntbaa1 = 0, ntbaa2 = 0;
   /* Early return if there are no references to match, we do not need
   to walk the access paths.

   Do not consider this as may-alias for stats - it is more useful
   to have information how many disambiguations happened provided that
   the query was meaningful.  */

   if (match1 == ref1 || !handled_component_p (ref1)
   || match2 == ref2 || !handled_component_p (ref2))
      return -1;

   auto_vec<tree, 16> component_refs1;
   auto_vec<tree, 16> component_refs2;

   /* Create the stack of handled components for REF1.  */
   while (handled_component_p (ref1) && ref1 != match1){
      /* We use TBAA only to re-synchronize after mismatched refs.  So we
      do not need to truncate access path after TBAA part ends.  */
      if (mtcs_alias_ends_tbaa_access_path_p/*!ends_tbaa_access_path_p*/(self,ref1))
         ntbaa1 = 0;
      else
         ntbaa1++;
      component_refs1.safe_push (ref1);
      ref1 = TREE_OPERAND (ref1, 0);
   }

   /* Create the stack of handled components for REF2.  */
   while (handled_component_p (ref2) && ref2 != match2){
      if (mtcs_alias_ends_tbaa_access_path_p/*!ends_tbaa_access_path_p*/(self,ref2))
         ntbaa2 = 0;
      else
         ntbaa2++;
      component_refs2.safe_push (ref2);
      ref2 = TREE_OPERAND (ref2, 0);
   }

   if (!flag_strict_aliasing){
      ntbaa1 = 0;
      ntbaa2 = 0;
   }

   bool mem_ref1 = TREE_CODE (ref1) == MEM_REF && ref1 != match1;
   bool mem_ref2 = TREE_CODE (ref2) == MEM_REF && ref2 != match2;

   /* If only one of access path starts with MEM_REF check that offset is 0
   so the addresses stays the same after stripping it.
   TODO: In this case we may walk the other access path until we get same
   offset.

   If both starts with MEM_REF, offset has to be same.  */
   if ((mem_ref1 && !mem_ref2 && !integer_zerop (TREE_OPERAND (ref1, 1)))
   || (mem_ref2 && !mem_ref1 && !integer_zerop (TREE_OPERAND (ref2, 1)))
   || (mem_ref1 && mem_ref2
   && !tree_int_cst_equal (TREE_OPERAND (ref1, 1),TREE_OPERAND (ref2, 1)))){
      ++self->alias_stats.nonoverlapping_refs_since_match_p_may_alias;
      return -1;
   }

   /* TARGET_MEM_REF are never wrapped in handled components, so we do not need
   to handle them here at all.  */
   gcc_checking_assert (TREE_CODE (ref1) != TARGET_MEM_REF && TREE_CODE (ref2) != TARGET_MEM_REF);

   /* Pop the stacks in parallel and examine the COMPONENT_REFs of the same
   rank.  This is sufficient because we start from the same DECL and you
   cannot reference several fields at a time with COMPONENT_REFs (unlike
   with ARRAY_RANGE_REFs for arrays) so you always need the same number
   of them to access a sub-component, unless you're in a union, in which
   case the return value will precisely be false.  */
   while (true){
      /* Track if we seen unmatched ref with non-zero offset.  In this case
      we must look for partial overlaps.  */
      bool seen_unmatched_ref_p = false;

      /* First match ARRAY_REFs an try to disambiguate.  */
      if (!component_refs1.is_empty ()  && !component_refs2.is_empty ()){
         unsigned int narray_refs1=0, narray_refs2=0;

         /* We generally assume that both access paths starts by same sequence
         of refs.  However if number of array refs is not in sync, try
         to recover and pop elts until number match.  This helps the case
         where one access path starts by array and other by element.  */
         for (narray_refs1 = 0; narray_refs1 < component_refs1.length ();narray_refs1++)
            if (TREE_CODE (component_refs1 [component_refs1.length() - 1 - narray_refs1]) != ARRAY_REF)
               break;

         for (narray_refs2 = 0; narray_refs2 < component_refs2.length (); narray_refs2++)
            if (TREE_CODE (component_refs2 [component_refs2.length()- 1 - narray_refs2]) != ARRAY_REF)
               break;
         for (; narray_refs1 > narray_refs2; narray_refs1--){
            ref1 = component_refs1.pop ();
            ntbaa1--;

            /* If index is non-zero we need to check whether the reference
            does not break the main invariant that bases are either
            disjoint or equal.  Consider the example:

            unsigned char out[][1];
            out[1]="a";
            out[i][0];

            Here bases out and out are same, but after removing the
            [i] index, this invariant no longer holds, because
            out[i] points to the middle of array out.

            TODO: If size of type of the skipped reference is an integer
            multiply of the size of type of the other reference this
            invariant can be verified, but even then it is not completely
            safe with !flag_strict_aliasing if the other reference contains
            unbounded array accesses.
            See   */

            if (!operand_equal_p (TREE_OPERAND (ref1, 1),cheap_array_ref_low_bound (ref1), 0))
               return 0;
         }
         for (; narray_refs2 > narray_refs1; narray_refs2--){
            ref2 = component_refs2.pop ();
            ntbaa2--;
            if (!operand_equal_p (TREE_OPERAND (ref2, 1),cheap_array_ref_low_bound (ref2), 0))
               return 0;
         }
         /* Try to disambiguate matched arrays.  */
         for (unsigned int i = 0; i < narray_refs1; i++){
            int cmp = nonoverlapping_array_refs_p (component_refs1.pop (),component_refs2.pop ());
            ntbaa1--;
            ntbaa2--;
            if (cmp == 1 && !partial_overlap){
               ++self->alias_stats.nonoverlapping_refs_since_match_p_no_alias;
               return 1;
            }
            if (cmp == -1){
               seen_unmatched_ref_p = true;
               /* We can not maintain the invariant that bases are either
               same or completely disjoint.  However we can still recover
               from type based alias analysis if we reach references to
               same sizes.  We do not attempt to match array sizes, so
               just finish array walking and look for component refs.  */
               if (ntbaa1 < 0 || ntbaa2 < 0){
                  ++self->alias_stats.nonoverlapping_refs_since_match_p_may_alias;
                  return -1;
               }
               for (i++; i < narray_refs1; i++){
                  component_refs1.pop ();
                  component_refs2.pop ();
                  ntbaa1--;
                  ntbaa2--;
               }
               break;
            }
            partial_overlap = false;
         }
      }

      /* Next look for component_refs.  */
      do{
         if (component_refs1.is_empty ()){
            ++self->alias_stats.nonoverlapping_refs_since_match_p_must_overlap;
            return 0;
         }
         ref1 = component_refs1.pop ();
         ntbaa1--;
         if (TREE_CODE (ref1) != COMPONENT_REF){
            seen_unmatched_ref_p = true;
            if (ntbaa1 < 0 || ntbaa2 < 0){
               ++self->alias_stats.nonoverlapping_refs_since_match_p_may_alias;
               return -1;
            }
         }
      }while (!RECORD_OR_UNION_TYPE_P (TREE_TYPE (TREE_OPERAND (ref1, 0))));

      do{
         if (component_refs2.is_empty ()){
            ++self->alias_stats.nonoverlapping_refs_since_match_p_must_overlap;
            return 0;
         }
         ref2 = component_refs2.pop ();
         ntbaa2--;
         if (TREE_CODE (ref2) != COMPONENT_REF){
            if (ntbaa1 < 0 || ntbaa2 < 0){
               ++self->alias_stats.nonoverlapping_refs_since_match_p_may_alias;
               return -1;
            }
            seen_unmatched_ref_p = true;
         }
      }while (!RECORD_OR_UNION_TYPE_P (TREE_TYPE (TREE_OPERAND (ref2, 0))));

      /* BIT_FIELD_REF and VIEW_CONVERT_EXPR are taken off the vectors
      earlier.  */
      gcc_checking_assert (TREE_CODE (ref1) == COMPONENT_REF && TREE_CODE (ref2) == COMPONENT_REF);

      tree field1 = TREE_OPERAND (ref1, 1);
      tree field2 = TREE_OPERAND (ref2, 1);

      /* ??? We cannot simply use the type of operand #0 of the refs here
      as the Fortran compiler smuggles type punning into COMPONENT_REFs
      for common blocks instead of using unions like everyone else.  */
      tree type1 = DECL_CONTEXT (field1);
      tree type2 = DECL_CONTEXT (field2);

      partial_overlap = false;

      /* If we skipped array refs on type of different sizes, we can
      no longer be sure that there are not partial overlaps.  */
      if (seen_unmatched_ref_p && ntbaa1 >= 0 && ntbaa2 >= 0
      && !operand_equal_p (TYPE_SIZE (type1), TYPE_SIZE (type2), 0)){
         ++self->alias_stats.nonoverlapping_refs_since_match_p_may_alias;
         return -1;
      }

      int cmp = nonoverlapping_component_refs_p_1 (field1, field2);
      if (cmp == -1){
         ++self->alias_stats.nonoverlapping_refs_since_match_p_may_alias;
         return -1;
      }else if (cmp == 1){
         ++self->alias_stats.nonoverlapping_refs_since_match_p_no_alias;
         return 1;
      }
   }
}

/* Return true if an indirect reference based on *PTR1 constrained
   to [OFFSET1, OFFSET1 + MAX_SIZE1) may alias a variable based on BASE2
   constrained to [OFFSET2, OFFSET2 + MAX_SIZE2).  *PTR1 and BASE2 have
   the alias sets BASE1_ALIAS_SET and BASE2_ALIAS_SET which can be -1
   in which case they are computed on-demand.  REF1 and REF2
   if non-NULL are the complete memory reference trees.  */
//原型 indirect_ref_may_alias_decl_p tree-ssa-alias.cc
static bool indirect_ref_may_alias_decl_p (MtcsAlias *self,tree ref1 ATTRIBUTE_UNUSED, tree base1,
                poly_int64 offset1, poly_int64 max_size1,
                poly_int64 size1,
                alias_set_type ref1_alias_set,
                alias_set_type base1_alias_set,
                tree ref2 ATTRIBUTE_UNUSED, tree base2,
                poly_int64 offset2, poly_int64 max_size2,
                poly_int64 size2,
                alias_set_type ref2_alias_set,
                alias_set_type base2_alias_set, bool tbaa_p)
{
  tree ptr1;
  tree ptrtype1, dbase2;

  gcc_checking_assert ((TREE_CODE (base1) == MEM_REF
         || TREE_CODE (base1) == TARGET_MEM_REF)
             && DECL_P (base2));

  ptr1 = TREE_OPERAND (base1, 0);
  poly_offset_int moff = mem_ref_offset (base1) << LOG2_BITS_PER_UNIT;

  /* If only one reference is based on a variable, they cannot alias if
     the pointer access is beyond the extent of the variable access.
     (the pointer base cannot validly point to an offset less than zero
     of the variable).
     ???  IVOPTs creates bases that do not honor this restriction,
     so do not apply this optimization for TARGET_MEM_REFs.  */
  if (TREE_CODE (base1) != TARGET_MEM_REF && !ranges_maybe_overlap_p (offset1 + moff, -1, offset2, max_size2))
    return false;

  /* If the pointer based access is bigger than the variable they cannot
     alias.  This is similar to the check below where we use TBAA to
     increase the size of the pointer based access based on the dynamic
     type of a containing object we can infer from it.  */
  poly_int64 dsize2;
  if (known_size_p (size1)
      && poly_int_tree_p (DECL_SIZE (base2), &dsize2)
      && known_lt (dsize2, size1))
    return false;

  /* They also cannot alias if the pointer may not point to the decl.  */
  if (!ptr_deref_may_alias_decl_p(self,ptr1, base2))
    return false;

  /* Disambiguations that rely on strict aliasing rules follow.  */
  if (!flag_strict_aliasing || !tbaa_p)
    return true;

  /* If the alias set for a pointer access is zero all bets are off.  */
  if (base1_alias_set == 0 || base2_alias_set == 0)
    return true;

  /* When we are trying to disambiguate an access with a pointer dereference
     as base versus one with a decl as base we can use both the size
     of the decl and its dynamic type for extra disambiguation.
     ???  We do not know anything about the dynamic type of the decl
     other than that its alias-set contains base2_alias_set as a subset
     which does not help us here.  */
  /* As we know nothing useful about the dynamic type of the decl just
     use the usual conflict check rather than a subset test.
     ???  We could introduce -fvery-strict-aliasing when the language
     does not allow decls to have a dynamic type that differs from their
     static type.  Then we can check
     !alias_set_subset_of (base1_alias_set, base2_alias_set) instead.  */
  if (base1_alias_set != base2_alias_set
      && !mtcs_alias_alias_sets_conflict_p/*!alias_sets_conflict_p*/(self,base1_alias_set, base2_alias_set))
    return false;

  ptrtype1 = TREE_TYPE (TREE_OPERAND (base1, 1));

  /* If the size of the access relevant for TBAA through the pointer
     is bigger than the size of the decl we can't possibly access the
     decl via that pointer.  */
  if (/* ???  This in turn may run afoul when a decl of type T which is
    a member of union type U is accessed through a pointer to
    type U and sizeof T is smaller than sizeof U.  */
      TREE_CODE (TREE_TYPE (ptrtype1)) != UNION_TYPE
      && TREE_CODE (TREE_TYPE (ptrtype1)) != QUAL_UNION_TYPE
      && compare_sizes (DECL_SIZE (base2),TYPE_SIZE (TREE_TYPE (ptrtype1))) < 0)
    return false;

  if (!ref2)
    return true;

  /* If the decl is accessed via a MEM_REF, reconstruct the base
     we can use for TBAA and an appropriately adjusted offset.  */
  dbase2 = ref2;
  while (handled_component_p (dbase2))
    dbase2 = TREE_OPERAND (dbase2, 0);
  poly_int64 doffset1 = offset1;
  poly_offset_int doffset2 = offset2;
  if (TREE_CODE (dbase2) == MEM_REF || TREE_CODE (dbase2) == TARGET_MEM_REF){
      doffset2 -= mem_ref_offset (dbase2) << LOG2_BITS_PER_UNIT;
      tree ptrtype2 = TREE_TYPE (TREE_OPERAND (dbase2, 1));
      /* If second reference is view-converted, give up now.  */
      if (same_type_for_tbaa(self,TREE_TYPE (dbase2), TREE_TYPE (ptrtype2)) != 1)
   return true;
    }

  /* If first reference is view-converted, give up now.  */
  if (same_type_for_tbaa(self,TREE_TYPE (base1), TREE_TYPE (ptrtype1)) != 1)
    return true;

  /* If both references are through the same type, they do not alias
     if the accesses do not overlap.  This does extra disambiguation
     for mixed/pointer accesses but requires strict aliasing.
     For MEM_REFs we require that the component-ref offset we computed
     is relative to the start of the type which we ensure by
     comparing rvalue and access type and disregarding the constant
     pointer offset.

     But avoid treating variable length arrays as "objects", instead assume they
     can overlap by an exact multiple of their element size.
     See gcc.dg/torture/alias-2.c.  */
  if (((TREE_CODE (base1) != TARGET_MEM_REF
       || (!TMR_INDEX (base1) && !TMR_INDEX2 (base1)))
       && (TREE_CODE (dbase2) != TARGET_MEM_REF
      || (!TMR_INDEX (dbase2) && !TMR_INDEX2 (dbase2))))
      && same_type_for_tbaa(self,TREE_TYPE (base1), TREE_TYPE (dbase2)) == 1){
      bool partial_overlap = (TREE_CODE (TREE_TYPE (base1)) == ARRAY_TYPE
               && (TYPE_SIZE (TREE_TYPE (base1))
               && TREE_CODE (TYPE_SIZE (TREE_TYPE (base1))) != INTEGER_CST));
      if (!partial_overlap  && !ranges_maybe_overlap_p (doffset1, max_size1, doffset2, max_size2))
   return false;
      if (!ref1 || !ref2
     /* If there is must alias, there is no use disambiguating further.  */
     || (!partial_overlap  && known_eq (size1, max_size1) && known_eq (size2, max_size2)))
   return true;
      int res = nonoverlapping_refs_since_match_p(self,base1, ref1, base2, ref2, partial_overlap);
      if (res == -1)
   return !nonoverlapping_component_refs_p(self,ref1, ref2);
      return !res;
    }

  /* Do access-path based disambiguation.  */
  if (ref1 && ref2 && (handled_component_p (ref1) || handled_component_p (ref2)))
    return aliasing_component_refs_p(self,ref1,
                  ref1_alias_set, base1_alias_set,
                  offset1, max_size1,
                  ref2,
                  ref2_alias_set, base2_alias_set,
                  offset2, max_size2);

  return true;
}

/* Return true if two memory references based on the variables BASE1
   and BASE2 constrained to [OFFSET1, OFFSET1 + MAX_SIZE1) and
   [OFFSET2, OFFSET2 + MAX_SIZE2) may alias.  REF1 and REF2
   if non-NULL are the complete memory reference trees.  */
//原型 decl_refs_may_alias_p tree-ssa-alias.cc
static bool decl_refs_may_alias_p (MtcsAlias *self,tree ref1, tree base1,
             poly_int64 offset1, poly_int64 max_size1,
             poly_int64 size1,
             tree ref2, tree base2,
             poly_int64 offset2, poly_int64 max_size2,
             poly_int64 size2)
{
   gcc_checking_assert (DECL_P (base1) && DECL_P (base2));

   /* If both references are based on different variables, they cannot alias.  */
   if (mtcs_alias_compare_base_decls/*!compare_base_decls*/(self,base1, base2) == 0)
      return false;

   /* If both references are based on the same variable, they cannot alias if
   the accesses do not overlap.  */
   if (!ranges_maybe_overlap_p (offset1, max_size1, offset2, max_size2))
      return false;

   /* If there is must alias, there is no use disambiguating further.  */
   if (known_eq (size1, max_size1) && known_eq (size2, max_size2))
      return true;

   /* For components with variable position, the above test isn't sufficient,
   so we disambiguate component references manually.  */
   if (ref1 && ref2
   && handled_component_p (ref1) && handled_component_p (ref2)
   && nonoverlapping_refs_since_match_p(self,NULL, ref1, NULL, ref2, false) == 1)
      return false;

   return true;
}


/* Return true if two indirect references based on *PTR1
   and *PTR2 constrained to [OFFSET1, OFFSET1 + MAX_SIZE1) and
   [OFFSET2, OFFSET2 + MAX_SIZE2) may alias.  *PTR1 and *PTR2 have
   the alias sets BASE1_ALIAS_SET and BASE2_ALIAS_SET which can be -1
   in which case they are computed on-demand.  REF1 and REF2
   if non-NULL are the complete memory reference trees. */

static bool indirect_refs_may_alias_p (MtcsAlias *self,tree ref1 ATTRIBUTE_UNUSED, tree base1,
            poly_int64 offset1, poly_int64 max_size1,
            poly_int64 size1,
            alias_set_type ref1_alias_set,
            alias_set_type base1_alias_set,
            tree ref2 ATTRIBUTE_UNUSED, tree base2,
            poly_int64 offset2, poly_int64 max_size2,
            poly_int64 size2,
            alias_set_type ref2_alias_set,
            alias_set_type base2_alias_set, bool tbaa_p)
{
   tree ptr1;
   tree ptr2;
   tree ptrtype1, ptrtype2;

   gcc_checking_assert ((TREE_CODE (base1) == MEM_REF
   || TREE_CODE (base1) == TARGET_MEM_REF)
   && (TREE_CODE (base2) == MEM_REF
   || TREE_CODE (base2) == TARGET_MEM_REF));

   ptr1 = TREE_OPERAND (base1, 0);
   ptr2 = TREE_OPERAND (base2, 0);

   /* If both bases are based on pointers they cannot alias if they may not
   point to the same memory object or if they point to the same object
   and the accesses do not overlap.  */
   if ((!cfun || gimple_in_ssa_p (cfun))
   && operand_equal_p (ptr1, ptr2, 0)
   && (((TREE_CODE (base1) != TARGET_MEM_REF
   || (!TMR_INDEX (base1) && !TMR_INDEX2 (base1)))
   && (TREE_CODE (base2) != TARGET_MEM_REF
   || (!TMR_INDEX (base2) && !TMR_INDEX2 (base2))))
   || (TREE_CODE (base1) == TARGET_MEM_REF
   && TREE_CODE (base2) == TARGET_MEM_REF
   && (TMR_STEP (base1) == TMR_STEP (base2)
   || (TMR_STEP (base1) && TMR_STEP (base2)
   && operand_equal_p (TMR_STEP (base1),
   TMR_STEP (base2), 0)))
   && (TMR_INDEX (base1) == TMR_INDEX (base2)
   || (TMR_INDEX (base1) && TMR_INDEX (base2)
   && operand_equal_p (TMR_INDEX (base1),
   TMR_INDEX (base2), 0)))
   && (TMR_INDEX2 (base1) == TMR_INDEX2 (base2)
   || (TMR_INDEX2 (base1) && TMR_INDEX2 (base2)
   && operand_equal_p (TMR_INDEX2 (base1),
   TMR_INDEX2 (base2), 0)))))){
      poly_offset_int moff1 = mem_ref_offset (base1) << LOG2_BITS_PER_UNIT;
      poly_offset_int moff2 = mem_ref_offset (base2) << LOG2_BITS_PER_UNIT;
      if (!ranges_maybe_overlap_p (offset1 + moff1, max_size1, offset2 + moff2, max_size2))
         return false;
      /* If there is must alias, there is no use disambiguating further.  */
      if (known_eq (size1, max_size1) && known_eq (size2, max_size2))
         return true;
      if (ref1 && ref2){
         int res = nonoverlapping_refs_since_match_p(self,NULL, ref1, NULL, ref2,false);
         if (res != -1)
            return !res;
      }
   }
   if (!ptr_derefs_may_alias_p (ptr1, ptr2))
      return false;

   /* Disambiguations that rely on strict aliasing rules follow.  */
   if (!flag_strict_aliasing || !tbaa_p)
      return true;

   ptrtype1 = TREE_TYPE (TREE_OPERAND (base1, 1));
   ptrtype2 = TREE_TYPE (TREE_OPERAND (base2, 1));

   /* If the alias set for a pointer access is zero all bets are off.  */
   if (base1_alias_set == 0 || base2_alias_set == 0)
      return true;

   /* Do type-based disambiguation.  */
   if (base1_alias_set != base2_alias_set
         && !mtcs_alias_alias_sets_conflict_p/*!alias_sets_conflict_p*/(self,base1_alias_set, base2_alias_set))
      return false;

   /* If either reference is view-converted, give up now.  */
   if (same_type_for_tbaa(self,TREE_TYPE (base1), TREE_TYPE (ptrtype1)) != 1
   || same_type_for_tbaa(self,TREE_TYPE (base2), TREE_TYPE (ptrtype2)) != 1)
      return true;

   /* If both references are through the same type, they do not alias
   if the accesses do not overlap.  This does extra disambiguation
   for mixed/pointer accesses but requires strict aliasing.  */
   if ((TREE_CODE (base1) != TARGET_MEM_REF
   || (!TMR_INDEX (base1) && !TMR_INDEX2 (base1)))
   && (TREE_CODE (base2) != TARGET_MEM_REF
   || (!TMR_INDEX (base2) && !TMR_INDEX2 (base2)))
   && same_type_for_tbaa(self,TREE_TYPE (ptrtype1),
   TREE_TYPE (ptrtype2)) == 1){
      /* But avoid treating arrays as "objects", instead assume they
      can overlap by an exact multiple of their element size.
      See gcc.dg/torture/alias-2.c.  */
      bool partial_overlap = TREE_CODE (TREE_TYPE (ptrtype1)) == ARRAY_TYPE;

      if (!partial_overlap && !ranges_maybe_overlap_p (offset1, max_size1, offset2, max_size2))
         return false;
      if (!ref1 || !ref2
      || (!partial_overlap  && known_eq (size1, max_size1) && known_eq (size2, max_size2)))
         return true;
      int res = nonoverlapping_refs_since_match_p(self,base1, ref1, base2, ref2,partial_overlap);
      if (res == -1)
         return !nonoverlapping_component_refs_p(self,ref1, ref2);
      return !res;
   }

   /* Do access-path based disambiguation.  */
   if (ref1 && ref2 && (handled_component_p (ref1) || handled_component_p (ref2)))
      return aliasing_component_refs_p(self,ref1,
                                       ref1_alias_set, base1_alias_set,
                                       offset1, max_size1,
                                       ref2,
                                       ref2_alias_set, base2_alias_set,
                                       offset2, max_size2);

   return true;
}

/* Return true, if the two memory references REF1 and REF2 may alias.  */
//原型 refs_may_alias_p_2 tree-ssa-alias.cc
static bool refs_may_alias_p_2 (MtcsAlias *self,ao_ref *ref1, ao_ref *ref2, bool tbaa_p)
{
   tree base1, base2;
   poly_int64 offset1 = 0, offset2 = 0;
   poly_int64 max_size1 = -1, max_size2 = -1;
   bool var1_p, var2_p, ind1_p, ind2_p;
   gcc_checking_assert ((!ref1->ref
         || TREE_CODE (ref1->ref) == SSA_NAME
         || DECL_P (ref1->ref)
         || TREE_CODE (ref1->ref) == STRING_CST
         || handled_component_p (ref1->ref)
         || TREE_CODE (ref1->ref) == MEM_REF
         || TREE_CODE (ref1->ref) == TARGET_MEM_REF
         || TREE_CODE (ref1->ref) == WITH_SIZE_EXPR)
         && (!ref2->ref
         || TREE_CODE (ref2->ref) == SSA_NAME
         || DECL_P (ref2->ref)
         || TREE_CODE (ref2->ref) == STRING_CST
         || handled_component_p (ref2->ref)
         || TREE_CODE (ref2->ref) == MEM_REF
         || TREE_CODE (ref2->ref) == TARGET_MEM_REF
         || TREE_CODE (ref2->ref) == WITH_SIZE_EXPR));

   /* Decompose the references into their base objects and the access.  */
   base1 = ao_ref_base (ref1);
   offset1 = ref1->offset;
   max_size1 = ref1->max_size;
   base2 = ao_ref_base (ref2);
   offset2 = ref2->offset;
   max_size2 = ref2->max_size;

   /* We can end up with registers or constants as bases for example from
   *D.1663_44 = VIEW_CONVERT_EXPR<struct DB_LSN>(__tmp$B0F64_59);
   which is seen as a struct copy.  */
   if (TREE_CODE (base1) == SSA_NAME
   || TREE_CODE (base1) == CONST_DECL
   || TREE_CODE (base1) == CONSTRUCTOR
   || TREE_CODE (base1) == ADDR_EXPR
   || CONSTANT_CLASS_P (base1)
   || TREE_CODE (base2) == SSA_NAME
   || TREE_CODE (base2) == CONST_DECL
   || TREE_CODE (base2) == CONSTRUCTOR
   || TREE_CODE (base2) == ADDR_EXPR
   || CONSTANT_CLASS_P (base2))
      return false;

   /* Two volatile accesses always conflict.  */
   if (ref1->volatile_p && ref2->volatile_p)
      return true;

   /* refN->ref may convey size information, do not confuse our workers
   with that but strip it - ao_ref_base took it into account already.  */
   tree ref1ref = ref1->ref;
   if (ref1ref && TREE_CODE (ref1ref) == WITH_SIZE_EXPR)
      ref1ref = TREE_OPERAND (ref1ref, 0);
   tree ref2ref = ref2->ref;
   if (ref2ref && TREE_CODE (ref2ref) == WITH_SIZE_EXPR)
      ref2ref = TREE_OPERAND (ref2ref, 0);

   /* Defer to simple offset based disambiguation if we have
   references based on two decls.  Do this before defering to
   TBAA to handle must-alias cases in conformance with the
   GCC extension of allowing type-punning through unions.  */
   var1_p = DECL_P (base1);
   var2_p = DECL_P (base2);
   if (var1_p && var2_p)
      return decl_refs_may_alias_p(self,ref1ref, base1, offset1, max_size1,
                                    ref1->size,
                                    ref2ref, base2, offset2, max_size2,
                                    ref2->size);

   /* We can end up referring to code via function and label decls.
   As we likely do not properly track code aliases conservatively
   bail out.  */
   if (TREE_CODE (base1) == FUNCTION_DECL
   || TREE_CODE (base1) == LABEL_DECL
   || TREE_CODE (base2) == FUNCTION_DECL
   || TREE_CODE (base2) == LABEL_DECL)
      return true;

   /* Handle restrict based accesses.
   ???  ao_ref_base strips inner MEM_REF [&decl], recover from that
   here.  */
   tree rbase1 = base1;
   tree rbase2 = base2;
   if (var1_p){
      rbase1 = ref1ref;
      if (rbase1)
         while (handled_component_p (rbase1))
            rbase1 = TREE_OPERAND (rbase1, 0);
   }
   if (var2_p){
      rbase2 = ref2ref;
      if (rbase2)
         while (handled_component_p (rbase2))
            rbase2 = TREE_OPERAND (rbase2, 0);
   }
   if (rbase1 && rbase2
   && (TREE_CODE (rbase1) == MEM_REF || TREE_CODE (rbase1) == TARGET_MEM_REF)
   && (TREE_CODE (rbase2) == MEM_REF || TREE_CODE (rbase2) == TARGET_MEM_REF)
   /* If the accesses are in the same restrict clique... */
   && MR_DEPENDENCE_CLIQUE (rbase1) == MR_DEPENDENCE_CLIQUE (rbase2)
   /* But based on different pointers they do not alias.  */
   && MR_DEPENDENCE_BASE (rbase1) != MR_DEPENDENCE_BASE (rbase2))
      return false;

   ind1_p = (TREE_CODE (base1) == MEM_REF
               || TREE_CODE (base1) == TARGET_MEM_REF);
               ind2_p = (TREE_CODE (base2) == MEM_REF
               || TREE_CODE (base2) == TARGET_MEM_REF);

   /* Canonicalize the pointer-vs-decl case.  */
   if (ind1_p && var2_p){
      std::swap (offset1, offset2);
      std::swap (max_size1, max_size2);
      std::swap (base1, base2);
      std::swap (ref1, ref2);
      std::swap (ref1ref, ref2ref);
      var1_p = true;
      ind1_p = false;
      var2_p = false;
      ind2_p = true;
   }
   /* First defer to TBAA if possible.  */
   if (tbaa_p  && flag_strict_aliasing
         && !mtcs_alias_alias_sets_conflict_p/*!alias_sets_conflict_p*/(self,
               mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,ref1),
               mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,ref2)))
      return false;
   /* If the reference is based on a pointer that points to memory
   that may not be written to then the other reference cannot possibly
   clobber it.  */
   if ((TREE_CODE (TREE_OPERAND (base2, 0)) == SSA_NAME
   && SSA_NAME_POINTS_TO_READONLY_MEMORY (TREE_OPERAND (base2, 0)))
   || (ind1_p && TREE_CODE (TREE_OPERAND (base1, 0)) == SSA_NAME
   && SSA_NAME_POINTS_TO_READONLY_MEMORY (TREE_OPERAND (base1, 0))))
      return false;

   /* Dispatch to the pointer-vs-decl or pointer-vs-pointer disambiguators.  */
   if (var1_p && ind2_p)
      return indirect_ref_may_alias_decl_p(self,ref2ref, base2,
                                                offset2, max_size2, ref2->size,
                                                mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,ref2),
                                                ao_ref_base_alias_set (ref2),
                                                ref1ref, base1,
                                                offset1, max_size1, ref1->size,
                                                mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,ref1),
                                                ao_ref_base_alias_set (ref1),
                                                tbaa_p);
   else if (ind1_p && ind2_p)
      return indirect_refs_may_alias_p(self,ref1ref, base1,
                                                offset1, max_size1, ref1->size,
                                                mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,ref1),
                                                ao_ref_base_alias_set (ref1),
                                                ref2ref, base2,
                                                offset2, max_size2, ref2->size,
                                                mtcs_alias_ao_ref_alias_set/*!ao_ref_alias_set*/(self,ref2),
                                                ao_ref_base_alias_set (ref2),
                                                tbaa_p);

   gcc_unreachable ();
}

/* Return true, if the two memory references REF1 and REF2 may alias
   and update statistics.  */
//原型 refs_may_alias_p_1 tree-ssa.alias.h  tree-ssa.alias.h
bool mtcs_alias_refs_may_alias_p_1 (MtcsAlias *self,ao_ref *ref1, ao_ref *ref2, bool tbaa_p)
{
   bool res = refs_may_alias_p_2(self,ref1, ref2, tbaa_p);
   if (res)
      ++self->alias_stats.refs_may_alias_p_may_alias;
   else
      ++self->alias_stats.refs_may_alias_p_no_alias;
   return res;
}

/* If the statement STMT may clobber the memory reference REF return true,
   otherwise return false.  */
//原型 stmt_may_clobber_ref_p_1 tree-ssa.alias.h  tree-ssa.alias.h
bool mtcs_alias_stmt_may_clobber_ref_p_1 (MtcsAlias *self,gimple *stmt, ao_ref *ref, bool tbaa_p)
{
   if (is_gimple_call (stmt)){
      tree lhs = gimple_call_lhs (stmt);
      if (lhs  && TREE_CODE (lhs) != SSA_NAME){
         ao_ref r;
         ao_ref_init (&r, lhs);
         if (mtcs_alias_refs_may_alias_p_1/*!refs_may_alias_p_1*/(self,ref, &r, tbaa_p))
            return true;
      }
      return call_may_clobber_ref_p_1 (as_a <gcall *> (stmt), ref, tbaa_p);
   }else if (gimple_assign_single_p (stmt)){
      tree lhs = gimple_assign_lhs (stmt);
      if (TREE_CODE (lhs) != SSA_NAME){
         ao_ref r;
         ao_ref_init (&r, lhs);
         return mtcs_alias_refs_may_alias_p_1/*!refs_may_alias_p_1*/(self,ref, &r, tbaa_p);
      }
   }else if (gimple_code (stmt) == GIMPLE_ASM)
      return true;

   return false;
}

//原型 stmt_may_clobber_ref_p tree-ssa.alias.h  tree-ssa.alias.h
bool mtcs_alias_stmt_may_clobber_ref_p (MtcsAlias *self,gimple *stmt, tree ref, bool tbaa_p)
{
   ao_ref r;
   ao_ref_init (&r, ref);
   return mtcs_alias_stmt_may_clobber_ref_p_1/*!stmt_may_clobber_ref_p_1*/(self,stmt, &r, tbaa_p);
}

/* Returns the reference alias set of the memory reference *REF.  */
//原型 ao_ref_alias_set tree-ssa.alias.h  tree-ssa.alias.h
alias_set_type mtcs_alias_ao_ref_alias_set (MtcsAlias *self,ao_ref *ref)
{
   if (ref->ref_alias_set != -1)
      return ref->ref_alias_set;
   if (!ref->ref)
      return 0;
   ref->ref_alias_set = mtcs_alias_get_alias_set/*!get_alias_set*/(self,ref->ref);
   return ref->ref_alias_set;
}

static void mtcsAliasInit(MtcsAlias *self)
{
   self->varargs_set = -1;
   self->frame_set=-1;
}

MtcsAlias *mtcs_alias_new(MtcsMode *mtcsMode)
{
    MtcsAlias *self = n_slice_alloc0 (sizeof(MtcsAlias));
    mtcs_component_set_mode((MtcsComponent*)self,mtcsMode);
    mtcsAliasInit(self);
    return self;
}
