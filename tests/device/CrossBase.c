#include "CrossBase.h"

impl$ CrossBase {

    __device__ CrossBase() {
        printf("CrossBase constructor\n");
    }

    __device__ void baseMethod() {
        printf("CrossBase::baseMethod\n");
    }

    __device__ ~CrossBase() {
        printf("CrossBase destructor\n");
    }
};
