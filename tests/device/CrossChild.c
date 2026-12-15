
#include "CrossChild.h"

impl$ CrossChild {

    __device__ CrossChild() {
        printf("CrossChild constructor\n");
    }

    __device__ void childMethod() {

        printf("CrossChild::childMethod\n");

        super$->baseMethod();
    }

    __device__ ~CrossChild() {
        printf("CrossChild destructor\n");
    }
};
