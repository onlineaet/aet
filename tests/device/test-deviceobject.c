#include <stdio.h>
#ifdef LOCAL_TEST
#include "aet/aet.h"
#include "mtcs/MtcsSystem.h"
#else
#include <aet.h>
#include <aet/mtcs/MtcsSystem.h>
#endif

public$ class$ Packed128{

   public$ float payload[4];
   public$ __device__ Packed128();
   public$ __device__ Packed128(const int4 data);

   public$ __device__ void setData(int4 bits);

   public$ __device__ Packed128 constant(float value);

   public$ __device__ Packed128 zeros();

   public$ __device__ Packed128 ones();

   public$ __device__ float get(int index);

   public$ __device__ int4 getBits();
   public$ __device__ void print();
   public$ __device__ void printBits();
   public$ __device__ void printInt();

};

impl$ Packed128{

   __device__ Packed128(){
       printf("Packed128 constructor\n");
   }
   __device__ Packed128(const int4 data){
      memcpy(payload, &data, sizeof(data));
   }
   __device__ void setData(int4 bits) {
      memcpy(payload, &bits, sizeof(bits));
   }
   __device__  Packed128 constant(float value) {
      Packed128 result =new$ Packed128();
      for(int k = 0; k < 4; ++k) {
         result.payload[k] = value;
      }
      return result;
   }
   __device__ Packed128 zeros() {
      return constant(0);
   }

   __device__ Packed128 ones() {
      return constant(1);
   }

   __device__ float get(int index) {
      return payload[index];
   }

   __device__ int4 getBits()  {
      int4 bits;
      memcpy(&bits, &payload, sizeof(bits));
      return bits;
   }

   __device__ void printBits() {
      unsigned int *p = (unsigned int *)payload;
      printf("payload = %08x, %08x, %08x, %08x\n",p[0], p[1], p[2], p[3]);
   }

   __device__ void printInt() {
      unsigned int *p = (unsigned int *)payload;
      printf("payload = %d, %d, %d, %d\n",p[0], p[1], p[2], p[3]);
   }

   __device__ void print() {
      printf("Packed128: %f %f %f %f\n",
      payload[0], payload[1],
      payload[2], payload[3]);
   }

   __device__ ~Packed128(){
      printf("Packed128 destructor\n");
    }
};

//定义父类：
public$ class$ BaseObject {
   public$ __device__ BaseObject();
   public$ __device__ void baseMethod();
   public$ __device__ ~BaseObject();
};

impl$ BaseObject {

   __device__ BaseObject() {
      printf("BaseObject constructor\n");
   }

   __device__ void baseMethod() {
      printf("BaseObject::baseMethod\n");
   }

   __device__ ~BaseObject() {
      printf("BaseObject destructor\n");
   }
};

public$ class$ MiddleObject extends$ BaseObject {
    public$ __device__ MiddleObject();
    public$ __device__ void middleMethod();
    public$ __device__ ~MiddleObject();
};



impl$ MiddleObject {

    __device__ MiddleObject() {
        printf("MiddleObject constructor\n");
    }

    __device__ void middleMethod() {
        printf("MiddleObject::middleMethod\n");
        super$->baseMethod();
    }

    __device__ ~MiddleObject() {
        printf("MiddleObject destructor\n");
    }
};

public$ class$ LowerObject extends$ MiddleObject {
    public$ __device__ LowerObject();
    public$ __device__ void lowerMethod();
    public$ __device__ ~LowerObject();
};

impl$ LowerObject {

    __device__ LowerObject() {
        printf("LowerObject constructor\n");
    }

    __device__ void lowerMethod() {
        printf("LowerObject::lowerMethod\n");

        // 调用直接父类实现
        super$->middleMethod();
    }

    __device__ ~LowerObject() {
        printf("LowerObject destructor\n");
    }
};


//定义子类：
public$ class$ ChildObject extends$ BaseObject {
    public$ __device__ ChildObject();
    public$ __device__ void childMethod();
    public$ __device__ ~ChildObject();
};

impl$ ChildObject {

   __device__ ChildObject() {
      printf("ChildObject constructor\n");
   }

   __device__ void childMethod() {
      printf("ChildObject::childMethod\n");
      super$->baseMethod();
   }

   __device__ ~ChildObject() {
      printf("ChildObject destructor\n");
   }
};


class$ TFirst{
   public$ static __inline__ __device__ int4 makeInt4(int x, int y, int z, int w) {
      int4 v;
      v.x = x;
      v.y = y;
      v.z = z;
      v.w = w;
      return v;
   }

   public$ __global__ void testStackObject();
   public$ __global__ void testNestedScope();
   public$ __global__ void testHeapObject();
   public$ __global__ void testParameterConstructor();
   public$ __global__ void testMemberCall();
   public$ __global__ void testInternalMemberCall();
   public$ __global__ void testReturnObject();
   public$ __global__ void testNestedObject();
   public$ __global__ void testMultipleObjects();
   public$ __global__ void testInheritanceLifecycle();
   public$ __global__ void testMultiLevelInheritance();
   public$ __global__ void testInterfaceDispatch();
   public$ __global__ void testCrossTranslationUnit();

};

public$ class$ PackedHolder {
    Packed128 *data;
    public$ __device__ PackedHolder();
    public$ __device__ void release();
};

impl$ PackedHolder {

   __device__ PackedHolder() {
      printf("PackedHolder constructor\n");
      data = new$ Packed128();
      data->setData(TFirst.makeInt4(1, 2, 3, 4));
   }

   __device__ void release() {
      if (data != NULL) {
         data->unref();
         data = NULL;
      }
   }

   __device__ ~PackedHolder() {
      printf("PackedHolder destructor\n");
      release();
   }
};

//测试 设备端接口多态
//接口定义：
public$ interface$ IDeviceAction {
    public$ __device__ void execute();
};

//具体类定义：
public$ class$ DeviceActionA implements$ IDeviceAction {
    public$ __device__ DeviceActionA();
    public$ __device__ ~DeviceActionA();
};

public$ class$ DeviceActionB implements$ IDeviceAction {
    public$ __device__ DeviceActionB();
    public$ __device__ ~DeviceActionB();
};

impl$ DeviceActionA {

    __device__ DeviceActionA() {
        printf("DeviceActionA constructor\n");
    }

    __device__ void execute() {
        printf("DeviceActionA::execute\n");
    }

    __device__ ~DeviceActionA() {
        printf("DeviceActionA destructor\n");
    }
};

impl$ DeviceActionB {

    __device__ DeviceActionB() {
        printf("DeviceActionB constructor\n");
    }

    __device__ void execute() {
        printf("DeviceActionB::execute\n");
    }

    __device__ ~DeviceActionB() {
        printf("DeviceActionB destructor\n");
    }
};

impl$ TFirst{

   //测试 01 栈对象创建和自动析构
   __global__ void testStackObject() {
       printf("test_stack_object begin\n");
       Packed128 p = new$ Packed128();
       p.setData(TFirst.makeInt4(1, 2, 3, 4));
       p.print();
       p.printBits();
       printf("test_stack_object end\n");
   }

   /*
    测试 02 嵌套作用域自动析构
   begin
   Packed128 constructor
   Packed128: ...
   inner scope end
   Packed128 destructor
   outer scope end
   */
   __global__ void testNestedScope() {
      printf("begin\n");
      {
         Packed128 p = new$ Packed128();
         p.print();
         printf("inner scope end\n");
      }
      printf("outer scope end\n");
   }

   /**
   * 测试 03 设备堆对象创建和显式释放
   * 主要验证：
   - 设备端 new$ 是否进入设备内存分配路径。
   - 构造函数是否正确执行。
   - unref() 是否调用具体对象的释放实现。
   - 最终是否调用 Packed128 的析构函数。
   */
   __global__ void testHeapObject() {
      printf("test_heap_object begin\n");
      Packed128 *p = new$ Packed128();
      p->setData(TFirst.makeInt4(10, 20, 30, 40));
      p->print();
      p->printBits();
      printf("before unref\n");
      p->unref();
      printf("after unref\n");
   }

   /**
    * 测试 04 带参数构造函数
    * 检查设备端构造参数的传递，以及聚合类型 int4 的参数处理。
    */
   __global__ void testParameterConstructor() {
       int4 data = TFirst.makeInt4(1, 2, 3, 4);
       Packed128 *p = new$ Packed128(data);
       p->print();
       p->printBits();
       p->unref();
   }

   /**
   * 测试 05  普通成员函数调用
   * - p->setData() 的调用。
   - p->get() 的返回值。
   - this 指针传递。
   - 成员函数调用生成的设备端代码。
   */
   __global__ void testMemberCall() {
      Packed128 *p = new$ Packed128();
      p->setData(TFirst.makeInt4(5, 6, 7, 8));
      float a = p->get(0);
      float b = p->get(1);
      printf("a=%f b=%f\n", a, b);
      p->unref();
   }

   /**
    * 测试 06  成员函数内部调用其他成员函数
    * 成员函数内部的调用。
     *检查返回对象的生命周期是否正确。
    */
   __global__ void testInternalMemberCall() {
       Packed128 *p = new$ Packed128();
       Packed128 zero = p->zeros();
       Packed128 one = p->ones();
       zero.print();
       one.print();
       p->unref();
   }

   /**
   * 测试 07  成员函数返回对象
   * - 设备端成员函数返回对象。
   - 聚合类型返回值处理。
   - 返回对象的所有权和清理。
   - 返回值是否发生重复析构或遗漏析构。
   */
   __global__ void testReturnObject() {
       Packed128 *p = new$ Packed128();
       Packed128 result = p->constant(3.14f);
       result.print();
       p->unref();
   }

   /**
   * 嵌套创建和多个对象测试
   * 测试 08 对象内部创建另一个对象
   * - 一个设备对象的构造函数中创建另一个设备对象。
   - 对象之间的指针关系。
   - 外层对象析构时释放内部对象。
   - 嵌套的 unref() 调用。
   - 注意：这个例子假定 PackedHolder 拥有 data 的所有权，因此由其析构函数释放。不要再单独对 holder->data 调用一次 unref()。
   */
   __global__ void testNestedObject() {
      PackedHolder *holder = new$ PackedHolder();
      holder->data->print();
      holder->unref();
   }

   /**
    *测试 09  多个对象独立创建和释放
    *采用不同于创建顺序的释放顺序，检查不同对象的引用计数和析构处理是否相互独立。
    */
   __global__ void testMultipleObjects() {
      Packed128 *a = new$ Packed128();
      Packed128 *b = new$ Packed128();
      Packed128 *c = new$ Packed128();

      a->setData(TFirst.makeInt4(1, 2, 3, 4));
      b->setData(TFirst.makeInt4(5, 6, 7, 8));
      c->setData(makeInt4(9, 10, 11, 12));

      a->printInt();
      b->printInt();
      c->printInt();

      b->unref();
      a->unref();
      c->unref();
   }

   /**
   * 测试 10  子类对象创建和析构
   * - 子类对象创建时父类构造函数是否执行。
   - 子类成员函数能否正常调用。
   - 释放子类对象时父类析构函数是否执行。
   - 构造和析构顺序是否符合 AET 的对象模型规则。
   */
   __global__ void testInheritanceLifecycle() {
       ChildObject *p = new$ ChildObject();
       p->childMethod();
       p->unref();
   }

   /**
   *  测试 11：设备对象多层继承
   *  验证 BaseObject → MiddleObject → ChildObject 三层继承关系：
   1. 创建 ChildObject 时，三个类的构造函数都能执行。
   2. ChildObject 能调用自身及中间父类的方法。
   3. super$ 能逐层调用指定父类的实现。
   4. 释放对象时，三个类的析构函数都能执行。
   5. 检查构造和析构顺序。
   预期关键输出：
   BaseObject constructor
   MiddleObject constructor
   LowerObject constructor

   LowerObject::lowerMethod
   MiddleObject::middleMethod
   BaseObject::baseMethod

   before unref
   LowerObject destructor
   MiddleObject destructor
   BaseObject destructor
   after unref
   */
   __global__ void testMultiLevelInheritance() {
       printf("testMultiLevelInheritance begin\n");
       LowerObject *p = new$ LowerObject();
       p->lowerMethod();
       printf("before unref\n");
       p->unref();
       printf("after unref\n");
   }

   /**
   测试 12：设备端接口多态
   测试目的：
   验证设备端接口机制是否正常工作：
   1. 具体类能够实现设备端接口。
   2. 具体对象能够转换为接口引用。
   3. 通过接口引用调用方法时，能够进入具体类的实现。
   4. 接口调用使用正确的设备端函数地址。
   5. 对象释放时，仍然能够正确执行具体类的析构函数。
   这里设计两个实现相同接口的类，避免只测试单一实现，无法判断是否真的经过了接口分派
   预期输出：
   DeviceActionA constructor
   DeviceActionB constructor
   DeviceActionA::execute
   DeviceActionB::execute
   DeviceActionA destructor
   DeviceActionB destructor
    */
   __global__ void testInterfaceDispatch() {

       printf("testInterfaceDispatch begin\n");

       DeviceActionA *a = new$ DeviceActionA();
       DeviceActionB *b = new$ DeviceActionB();

       // 转换为接口引用
       IDeviceAction *actionA = (IDeviceAction *)a;
       IDeviceAction *actionB = (IDeviceAction *)b;

       // 通过接口调用
       actionA->execute();
       actionB->execute();

       a->unref();
       b->unref();

       printf("testInterfaceDispatch end\n");
   }

#include "CrossChild.h"
   /**
   * 测试 13：跨编译单元设备对象调用
   * 测试目的：
   验证父类和子类分别位于不同源文件时，设备端对象及成员函数能否正常工作。
   重点检查：
   1. 父类设备端构造函数、析构函数和成员函数的声明与定义跨编译单元关联。
   2. 子类设备端构造函数、析构函数和成员函数的跨单元调用。
   3. 子类通过 super$ 调用父类方法时，能够找到另一个编译单元中的父类实现。
   4. 设备端函数声明、定义和链接处理正确。
   5. 不会因为跨编译单元而产生函数重复定义或调用目标错误。
   这里使用独立的 CrossBase 和 CrossChild，避免与前面测试中的类定义冲突。
   */
   __global__ void testCrossTranslationUnit() {
       printf("testCrossTranslationUnit begin\n");
       CrossChild *p = new$ CrossChild();
       p->childMethod();
       // 直接调用父类方法
       p->baseMethod();
       p->unref();
       printf("testCrossTranslationUnit end\n");
   }
};

int main()
{
#ifdef LOCAL_TEST
   MtcsSystem.init();
#endif
   TFirst t=new$ TFirst();
//   t.testStackObject();
//   t.testNestedScope();
//   t.testHeapObject();
//   t.testParameterConstructor();
//   t.testMemberCall();
//   t.testInternalMemberCall();
//   t.testReturnObject();
//   t.testNestedObject();
//   t.testMultipleObjects();
//   t.testInheritanceLifecycle();
//   t.testMultiLevelInheritance();
     //t.testInterfaceDispatch();
     t.testCrossTranslationUnit();
   return 0;
}



