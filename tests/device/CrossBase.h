
#ifndef __CROSS_BASE_H__
#define __CROSS_BASE_H__

#ifdef LOCAL_TEST
#include "aet/aet.h"
#else
#include <aet.h>
#endif

public$ class$ CrossBase {

    public$ __device__ CrossBase();

    public$ __device__ void baseMethod();

    public$ __device__ ~CrossBase();
};

#endif /* __CROSS_BASE_H__ */
