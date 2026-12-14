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
 * base on cfgloop.cc
 */

#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "backend.h"
#include "rtl.h"
#include "tree.h"
#include "predict.h"
#include "memmodel.h"
#include "emit-rtl.h"
#include "cfgloop.h"
#include "explow.h"
#include "expr.h"
#include "graphds.h"
#include "sreal.h"
#include "regs.h"
#include "function-abi.h"
#include "dumpfile.h"

#include "mtcscfganal.h"
#include "mtcstarget.h"

static void mtcsCfganalInit(MtcsCfganal *self)
{

}

/* This function will add a fake edge between any block which has no
   successors, and the exit block. Some data flow equations require these
   edges to exist.  */
//原型 add_noreturn_fake_exit_edges cfganal.h cfganal.cc
void mtcs_cfganal_add_noreturn_fake_exit_edges (MtcsCfganal *self)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsCfg *mtcsCfg=mtcs_target_get_cfg(mtcsTarget);

   basic_block bb;

   FOR_EACH_BB_FN (bb, cfun)
      if (EDGE_COUNT (bb->succs) == 0)
         mtcs_cfg_make_single_succ_edge/*!make_single_succ_edge*/(mtcsCfg,bb, EXIT_BLOCK_PTR_FOR_FN (cfun), EDGE_FAKE);
}

/* This routine will remove any fake predecessor edges for a basic block.
   When the edge is removed, it is also removed from whatever successor
   list it is in.  */
//原型 remove_fake_predecessors cfganal.cc
static void remove_fake_predecessors (MtcsCfganal *self,basic_block bb)
{
   MtcsMode *mtcsMode=MTCS_GET_MODE_OBJECT(self);
   MtcsTarget *mtcsTarget=(MtcsTarget *)mtcsMode->target;
   MtcsCfgContext *mtcsCfgContext=mtcs_target_get_cfg_context(mtcsTarget);

   edge e;
   edge_iterator ei;

   for (ei = ei_start (bb->preds); (e = ei_safe_edge (ei)); ){
      if ((e->flags & EDGE_FAKE) == EDGE_FAKE)
         mtcs_cfg_context_remove_edge/*!remove_edge*/(mtcsCfgContext,e);
      else
         ei_next (&ei);
   }
}


/* This routine will remove all fake edges to the EXIT_BLOCK.  */
//原型 remove_fake_exit_edges cfganal.h cfganal.cc
void mtcs_cfganal_remove_fake_exit_edges (MtcsCfganal *self)
{
   remove_fake_predecessors(self,EXIT_BLOCK_PTR_FOR_FN (cfun));
}

MtcsCfganal *mtcs_cfganal_new(MtcsMode *mtcsMode)
{
   MtcsCfganal *self = n_slice_alloc0 (sizeof(MtcsCfganal));
   mtcs_component_set_mode((MtcsComponent *)self,mtcsMode);
   mtcsCfganalInit(self);
   return self;
}

