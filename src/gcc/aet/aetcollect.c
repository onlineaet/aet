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
#define INCLUDE_UNIQUE_PTR
#define INCLUDE_MEMORY
#include "system.h"
#include "coretypes.h"
#include "tm.h"
#include "filenames.h"
#include "file-find.h"
#include "simple-object.h"
#include "lto-section-names.h"
#include <dirent.h>

#include <vector>
#include <string>
#include <queue>
#include <thread>
#include <future>
#include <mutex>
#include <condition_variable>
#include <iostream>
#include "simple-object.h"
#include <utime.h>

#include "collect2.h"
#include "collect2-aix.h"
#include "collect-utils.h"
#include "diagnostic.h"
#include "demangle.h"
#include "obstack.h"
#include "intl.h"
#include "version.h"
#include "toplev.h"
#include "aetmicro.h"
#include "nlib.h"

#define SEPARATION  "#$%"  //与gcc.c中的一样
#define ADDITIONAL_MIDDLE_AET_FILE  "temp_func_track_45.c"

/**
 * 实现collect2.h声明的函数
 * extern char  **aet_collect(int type,const char *prog,char ** ld_argv,const char *atsuffix);
 */
static int    createAetLib(char **appendArgs,char **ld_argv,int argc,int usemtcs);
static void   collectUseLibFile(const char *prog,char **ld_argv,
                  const char *atsuffix,char *objectRootPath,int usemtcs);
static int    getGccInstallPath(char *path);
static char  *compileSingleFile(char *gcc,char *objectRootPath,char *src,char *dest,char **argv,int count);

#define NULL (void*)0
/**
  * 得到当前时间的毫秒数
  */
static inline  nuint64 gettime()
{
   struct timeval tve;
   gettimeofday(&tve,NULL);
   return tve.tv_sec*1000+tve.tv_usec/1000;
}

struct command
{
  const char *prog;     /* program name.  */
  const char **argv;        /* vector of args.  */
};

static int getArgc(char **ld_argv)
{
    int count=0;
    while(ld_argv[count]){
     count++;
    }
    return count;
}

/**
 * 字符串转成按delimiter分隔的字符串数组。
 */
static int  gsplit (const char *string,const char *delimiter,char **buffers,int length)
{
   if(!string)
      return 0;
   char *s;
   const char *remainder;
   remainder = string;
   s = strstr (remainder, delimiter);
   int count=0;
   if (s){
      int  delimiter_len = strlen (delimiter);
      while (s){
         int len;
         len = s - remainder;
         char *item = XNEWVEC (char, len + 1);
         memset(item,0,len+1);
         strncpy(item,remainder,len);
         item[len]='\0';
         if(count>=length){
             printf("gsplit时数据数据溢出 length:%d\n",length);
             abort();
         }
         buffers[count++]=item;
         remainder = s + delimiter_len;
         s = strstr (remainder, delimiter);

      }
   }
   if (*string){
      int len=strlen(remainder);
      if(len>0){
         char *item = XNEWVEC (char, len + 1);
         memset(item,0,len+1);
         strncpy(item,remainder,len);
         item[len]='\0';
         buffers[count++]=item;
      }
   }
   return count;
}

/**
 * 获取文件最后的修改时间
 */
static unsigned long long  getLastModified(char *file)
{
   struct stat64 sb;
   unsigned long long rv=0;
   if (stat64(file, &sb) == 0){
      rv = sb.st_mtime;
   }
   return rv;
}

/**
 * 读文件
 */
static int readFile(char *fileName,char *buffer,int size)
{
   FILE *fp=fopen(fileName,"r");
   if(!fp){
      return 0;
   }
   int rev = fread(buffer, sizeof(char), size, fp);
   fclose(fp);
   if(rev<=0)
      return  0;
   buffer[rev]='\0';
   return rev;
}

/**
 * 加入节到生成的目标中。原方案是:改elf头中的9-16字节，但加载时出错。
 * 可以快速判断是不是aet文件。
 */
static char *note_aet=R"%%%(
   .section .note.aet, "a", @note
   .align 4
   .long 4              /* namesz */
   .long 16             /* descsz */
   .long 0x01           /* type */
   
   .asciz "AET"
   .align 4
   
   .long  0x61746531    /* magic是 '0x61746531=aet1'*/
   .short 0x0100        /* version */
   .short 0x0001        /* ABI */
   .long 0
   .section .note.GNU-stack,"",@progbits
   )%%%";

static char *mainCode=R"%%%(
   int main()
   {
     return 0;
   }
   )%%%";

static char *compileNote(char *gcc,char *objectRootPath)
{
   char dest[255];
   sprintf(dest,"%s/note_aet.o",objectRootPath);
   if(file_exists(dest))
      return xstrdup(dest);
   char src[255];
   sprintf(src,"%s/note_aet.S",objectRootPath);
   FILE *fp=fopen(src,"w");
   fwrite(note_aet,1,strlen(note_aet),fp);
   fclose(fp);
   //gcc -c aet_note.S -o aet_note.o

   char **real_argv = XCNEWVEC (char *, 6);
   const char ** argv = CONST_CAST2 (const char **, char **,real_argv);
   argv[0] = gcc;
   argv[1] = "-c";
   argv[2] = src;
   argv[3] = "-o";
   argv[4] = dest;
   argv[5] = (char *) 0;
   struct pex_obj *pex;
   pex = collect_execute (gcc, real_argv, NULL, NULL,PEX_LAST | PEX_SEARCH,false, NULL);
   int ret = collect_wait (gcc, pex);
   if (ret){
      error ("gcc returned %d exit status", ret);
      exit (ret);
   }
   return xstrdup(dest);
}

static char *compileMain(char *gcc,char *objectRootPath)
{
   char dest[255];
   sprintf(dest,"%s/temp_main.o",objectRootPath);
   if(file_exists(dest))
      return xstrdup(dest);
   char src[255];
   sprintf(src,"%s/temp_main.c",objectRootPath);
   FILE *fp=fopen(src,"w");
   fwrite(mainCode,1,strlen(mainCode),fp);
   fclose(fp);

   char **real_argv = XCNEWVEC (char *, 6);
   const char ** argv = CONST_CAST2 (const char **, char **,real_argv);
   argv[0] = gcc;
   argv[1] = "-c";
   argv[2] = src;
   argv[3] = "-o";
   argv[4] = dest;
   argv[5] = (char *) 0;
   struct pex_obj *pex;
   pex = collect_execute (gcc, real_argv, NULL, NULL,PEX_LAST | PEX_SEARCH,false, NULL);
   int ret = collect_wait (gcc, pex);
   if (ret){
      error ("gcc returned %d exit status", ret);
      exit (ret);
   }else{
      ;//printf("编译完成了最小的main文件 成功了。\n");
   }
   return xstrdup(dest);
}

//用户链接参数中没有 -noaetinclude
static bool isNoInclude()
{
   char *ok=getenv ("GCC_AET_NO_INCLUDE");
   return ok!=NULL;
}

#define CHECK_FILE_LIST_NAME_NEW                "aet_iface_check_list.o"
#define SAVE_LIB_PARM_FILE_NEW                  "aet_collect2_lib_name.o"
#define AET_FUNC_WITH_GB_FILE_LIST_NAME_NEW     "func_with_gb_list_file.o"   //泛型块函数文件殂表
#define GENERIC_MODEL_INDEX_FILE_LIST_NAME_NEW  "generic_model_index.o"  //新建泛型对象，调用泛型函数的文件名列表
#define AET_MTCS_LINK_FILE_LIST_NAME_NEW        "mtcs_link_func_index_file.o" //保存需要链接的mtcs函数文件名


/**
 *
 * 下面代码模拟链接，获取所有库并保存在文件 SAVE_LIB_PARM_FILE (aet_collect2_ld_lib_name.o)
 * 在编译middlefile.c前，打开库文件 SAVE_LIB_PARM_FILE 读取它的内容
 */
static void collectUseLibFile(const char *prog,char **ld_argv,
      const char *atsuffix,char *objectRootPath,int usemtcs)
{
   char *gcc = c_file_name;
   char outFileName[255];
   sprintf(outFileName,"%s/%s",objectRootPath,SAVE_LIB_PARM_FILE_NEW);
   // 1. 首先获取库文件列表
   //printf("collectUseLibFile 00 outFileName:%s objectPath:%s %s\n",outFileName,objectRootPath,getenv ("COLLECT_GCC"));
   int argc = 0;
   // 1. 计算参数个数
   while (ld_argv[argc])
      argc++;
   char *appends[10];
   int appendCount=createAetLib(appends,ld_argv,argc,usemtcs);
  // printf("1. 计算参数个数 :%d prog:%d 加libaet:%d\n",argc,prog,appendCount);
   // 2. 分配新数组 (原参数 + 3: --trace, -o, /dev/null)
   char **real_argv = XCNEWVEC (char *, argc+2+1+appendCount);
   char ** trace_argv = CONST_CAST2 (const char **, char **,real_argv);

   int i;
   int count=0;
   // 3. 复制程序名
   trace_argv[count++] = xstrdup(ld_argv[0]);
   // 4. 添加 --trace
   trace_argv[count++] = xstrdup("--trace");

   for(i=0;i<appendCount;i++)
      trace_argv[count++] = appends[i];

   char *mainobj=compileMain(gcc,objectRootPath);
   trace_argv[count++] = xstrdup(mainobj);

   for(i=1;i<argc;i++){
      char *item=ld_argv[i];
      if (strcmp(item, "-o") == 0) {
         trace_argv[count++]=xstrdup(item);
         trace_argv[count++]=xstrdup("/dev/null");
         i++;
      }else {
         if(startswith(item,objectRootPath) && endswith(item,".o"))
            continue;
         else
            trace_argv[count++]=xstrdup(item);
      }
   }
   // 5. 执行
   struct pex_obj *pex = collect_execute(prog, trace_argv,
         outFileName, "/dev/null",PEX_LAST | PEX_SEARCH,  HAVE_GNU_LD && at_file_supplied, atsuffix);
   collect_wait(prog, pex);
   // 6. 清理
   for (int i = 0; i<argc+2; i++) {
      if(trace_argv[i]!=NULL){
         free(trace_argv[i]);
      }
   }
   free(trace_argv);
   //重要，否则可能报multiple definition of `main';...temp_main.o:temp_main.c
   //因为temp_main.c 可能创建在输出对象的路径里。
   remove(mainobj);
}

static bool haveParam(char *param,char **ld_argv,int argc)
{
   int i;
   for(i=0;i<argc;i++){
      if(strcmp(param,ld_argv[i])==0){
         //用户已经加入库路径了
         return true;
      }
   }
   return false;
}

static bool haveCudaLibPath(char **ld_argv,int argc)
{
   int i;
   for(i=0;i<argc;i++){
      if(startswith(ld_argv[i],"-L")==0){
         if(strstr(ld_argv[i],"cuda"))
            return true;
      }
   }
   return false;
}

/**
 * 如果用户参数中没有 -noaetinclude 自动加入libaet.so libaet_cuda.so到链接器中。
 * 如果用户加了，跳过。
 * libaet.so libaet_cudao.so 安装在gcc-aet的 lib64/目录下。
 */
static int createAetLib(char **appendArgs,char **ld_argv,int argc,int usemtcs)
{
   //用户参数中没有 -noaetinclude，现在加入libaet.so libaet_cuda.so
   bool addLibAet=false;
   bool addLibAetCuda=false;
   if(isNoInclude())
      return 0;
   //在编译aet时也编译libaet,这时 gcc还未安装，并且 gcc是xgcc,所以在编库时不能进入到这里。
   char aetInstallPath[PATH_MAX];
   int ret =getGccInstallPath(aetInstallPath);
   if(ret==0){
      printf("严重错误 不是gcc :%s\n",c_file_name);
      exit(0);
      return 0;
   }

   if(!haveParam("-laet",ld_argv,argc)){
      addLibAet=true;
   }

   if(!haveParam("-laet_cuda",ld_argv,argc)){
      addLibAetCuda=true;
      char fileName[256];
      sprintf(fileName,"%s/lib64/libaet_cuda.so",aetInstallPath);
      if(!file_exists(fileName))
         addLibAetCuda=false;
   }
   if(addLibAetCuda && usemtcs==0)
      addLibAetCuda = false;
   int count=0;
   if(addLibAet || addLibAetCuda){
      char lPath[512];
      sprintf(lPath,"-rpath=%s/lib64",aetInstallPath);
      if(!haveParam(lPath,ld_argv,argc)){
         appendArgs[count++] = xstrdup(lPath);
      }
      if(addLibAet)
         appendArgs[count++] = xstrdup("-laet");
      if(addLibAetCuda){
         appendArgs[count++] = xstrdup("-laet_cuda");
         if(!haveCudaLibPath(ld_argv,argc)){
            if(file_exists("/usr/local/cuda/")){
               appendArgs[count++] = xstrdup("-L/usr/local/cuda/lib64");
            }else if (file_exists("/opt/cuda/")){
               appendArgs[count++] = xstrdup("-L/opt/cuda/lib64");
            }
         }
         if(!haveParam("-lcuda",ld_argv,argc)){
            appendArgs[count++] = xstrdup("-lcuda");
         }
         if(!haveParam("-lcudart",ld_argv,argc)){
            appendArgs[count++] = xstrdup("-lcudart");
         }
         if(!haveParam("-lnvJitLink",ld_argv,argc)){
            appendArgs[count++] = xstrdup("-lnvJitLink");
         }
      }
   }
   return count;
}

static int getGccInstallPath(char *path)
{
   char *exe=c_file_name;
   while(1){
      char *temp = strrchr(exe,'/');
      if(temp){
         int len=strlen(exe)-strlen(temp);
         memcpy(path,exe,len);
         path[len]='\0';
         char file[512];
         sprintf(file, "%s/libexec/gcc", path);
         if(file_exists(file)){
            return 1;
         }
         exe=path;
      }else{
         printf("没找到安装路径\n");
         break;
      }
   }
   return 0;
}

static char * compileSingleFile(char *gcc,char *objectRootPath,char *src,
      char *dest,char **appendArgv,int appendCount)
{
   struct pex_obj *pex;
   char **real_argv = XCNEWVEC (char *, 6+appendCount);
   const char ** argv = CONST_CAST2 (const char **, char **,real_argv);
   argv[0] = gcc;
   int i;
   for(i=0;i<appendCount;i++)
      argv[1+i]=appendArgv[i];
   argv[1+i] = "-o";
   argv[2+i] = dest;
   argv[3+i] = "-c";
   argv[4+i] = src;
   argv[5+i] = (char *) 0;
   pex = collect_execute (gcc, real_argv, NULL, NULL,PEX_LAST | PEX_SEARCH,false, NULL);
   int ret = collect_wait (gcc, pex);
   if (ret){
      error ("gcc returned %d exit status", ret);
      exit (ret);
   }else{
      printf("编译 %s 成功了!\n",src);
   }
   return dest;
}

/**
 * 打印链接参数
 */
static void printLdArgv(char **ld_argv,char *explain)
{
   int i=0;
   while(ld_argv[i]!=(char*)0){
      printf("输出链接参数 %s:%d %s\n",explain,i,ld_argv[i]);
      i++;
   }
}

////////////////////------------------------------
//中间过程的核心功能 target = -shared 或 -static 或可执行文件
static char *compileMiddleFile(char *gcc,char *objectRootPath,char *aetprog,
      char *collectFileList,int target,unsigned long long lastTime)
{
   char src[255];
   sprintf(src,"%s/%s",objectRootPath,ADDITIONAL_MIDDLE_AET_FILE);
   char dest[255];
   sprintf(dest,"%s/%s",objectRootPath,ADDITIONAL_MIDDLE_AET_FILE);
   int destLen=strlen(dest);
   dest[destLen-1]='o';
   if(file_exists(dest)){
      unsigned long long otime= getLastModified(dest);
      if(lastTime!=0 && otime>=lastTime){
         printf("最后的.o文件的修改时间大于等于源文件temp_func_track_45.c,不需要编译。last:%llu ofile:%llu\n",lastTime,otime);
         return xstrdup(dest);
      }
      remove(dest);
   }

   int total = strlen(aetprog)+strlen(collectFileList);
   char *codes=xmalloc(total*2+256);
   codes[0]='\0';
   char writeContent[256];
   int compileType = 0;
   sprintf(writeContent,"%s %d %d \n",RID_AET_GOTO_STR,GOTO_COMPILE_TYPE,compileType);
   strcat(codes,writeContent);
   strcat(codes,"R\"%%%(");
   strcat(codes,aetprog);
   strcat(codes,SEPARATION);
   strcat(codes,collectFileList);
   strcat(codes,SEPARATION);
   char targetStr[10];
   sprintf(targetStr,"%d",target);
   strcat(codes,targetStr);
   strcat(codes,")%%%\"\n");
   FILE *fw=fopen(src,"w");
   fwrite(codes,1,strlen(codes),fw);
   fclose(fw);
   char libparams[255];
   sprintf(libparams,"-Daetlib%s/%s",objectRootPath,SAVE_LIB_PARM_FILE_NEW);
   char *argv[1];
   argv[0]=libparams;
   char *objectFile= compileSingleFile(gcc,objectRootPath,src,dest,argv,1);
   if(objectFile)
      return xstrdup(objectFile);
   return NULL;
}

/**
 * objfiles是在aetcollect.c中根据保存在节aetporg中的o文件创建的全路径名。
 * objfile可能不是全路径名，所以加入 endswith比较。
 */
static char* getParams(char *ofile)
{
   char newfile[256];
   sprintf(newfile,"%s.collect.o",ofile);//来自middlefile.c中的saveFile
   FILE *fp=fopen(newfile,"r");
   if(!fp)
      return NULL;
   char content[1024];
   int rev = fread(content,1,1024,fp);
   fclose(fp);
   content[rev]='\0';
   char *key="params=";
   char *str=strstr(content,key);
   if(!str){
      printf("严重错误，退出:%s\n",content);
      exit(0);
   }
   str=str+strlen(key);
   char *rex=strstr(str,"\n");
   int len=strlen(str)-strlen(rex);
   char *value=xmalloc(len+1);
   memcpy(value,str,len);
   value[len]='\0';
   return value;
}


/**
 * dncl = -Dnclcompilefile+文件名
 * srcFile 源.c文件
 * srcFile对应的编译参数存在文件 oFile+parm.o文件中。在genericinfo.c generic_info_save中写入参数
 */
static void createSecondCompileParms (char *dncl,char *srcFile,char *params,struct command *cmds,int index)
{
   char *items[1024];
   int argc=  gsplit (params,SEPARATION,items,1024);
   if(items[argc-1]==NULL || !strcmp(items[argc-1],"")){
      printf("取出的最后一个参数是空的或长度是0 %s 参数个数:%d\n",srcFile,items[argc-1],argc);
      argc--;
   }
   char **real_argv = XCNEWVEC (char *, argc+2);
   const char ** argv = CONST_CAST2 (const char **, char **,real_argv);
   int i;
   for(i=0;i<argc;i++){
      argv[i] = items[i];
   }
   gcc_assert(strcmp(items[argc-1],srcFile)==0);

   argv[argc] = xstrdup(dncl);
   argv[argc+1] = (char *) 0;
   cmds[index].prog=items[0];
   cmds[index].argv=argv;
   //for(i=0;i<argc;i++)
     // printf("secondCompileGeneric data i:%d %s\n",i,argv[i]);
}

static void secondCompile(char *gcc,struct command *commands,int n_commands,char **cfile,int type)
{
   char *typeStr=NULL;
   if(type==0)
      typeStr="泛型";
   else if(type==1)
      typeStr="super call";

   int i;
   struct pex_obj *pexes[n_commands];
   for(i=0;i<n_commands;i++){
      pexes[i]=pex_init (0,gcc,NULL);
      if (pexes[i] == NULL)
         fatal_error (input_location, "%<pex_init%> failed: %m");
   }

   for (i = 0; i < n_commands; i++){
      const char *errmsg;
      int err;
      const char *string = commands[i].argv[0];
      errmsg = pex_run (pexes[i], PEX_LAST | PEX_SEARCH,string,
      CONST_CAST (char **, commands[i].argv),NULL, NULL, &err);
      if (errmsg != NULL){
         errno = err;
         fatal_error (UNKNOWN_LOCATION,err ? "cannot execute %qs: %s: %m": "cannot execute %qs: %s",string, errmsg);
      }
   }

   int ok=-1;
   for (i = 0; i < n_commands; i++){
      int status=0;
      if (!pex_get_status (pexes[i], 1, &status)){
         fatal_error (UNKNOWN_LOCATION, "failed to get exit status: %m");
      }
      pex_free (pexes[i]);
      if(status==0){
         printf("编译%s文件第二次成功%s pid:%d\n",typeStr,cfile[i],getpid());
      }else{
         printf("编译%s文件第二次失败%s status:%d\n",typeStr,cfile[i],status);
         ok=i;
      }
   }
   if(ok>=0){
      fatal_error (UNKNOWN_LOCATION, "编译泛型文件第二次失败:%qs",cfile[ok]);
   }
}

/**
 * 判断是否需要第二次编译
 */
static bool needSecondCompile(char *src,char *ofile)
{
   char secondFile[255];
   sprintf(secondFile,"%s.%s",ofile,SECOND_COMPILE_OUTPUT_FILE);
   if(!file_exists(ofile)){
      fatal_error (UNKNOWN_LOCATION, "第二次编译时，缺失输出文件%qs,clean后重新编译！",ofile);
   }
   if(!file_exists(secondFile))
      return true;
   unsigned long long st= getLastModified(secondFile);
   unsigned long long ot= getLastModified(ofile);
   if(ot>st)
      return true;
   return false;
}

/**
 * 编译泛型有关的文件
 * fileName的内容如下：用逗号分开
 * .../_block_func__0.c,../ai0.c,.../ai0.o
 * 原_block_func__0.c不再单独编译，_block_func__0.c也被改名为_block_func__0.o
 * 如果与二次编译的supercall文件重复已经在编译temp_func_track_45.c时middlefile.c中处理了。
 */
static void compileGeneric(char *gcc,char *objectRootPath)
{
   //与genericcode.c中的generic_code_create_block_codes
   //创建保存块信息的文件名方法一样，在blockListFileName追加.o
   char fileName[512];
   //这是与aetcollect的协议 在ifaceimpl.c中也有类似
   sprintf(fileName,"%s/%s",objectRootPath,AET_GENERIC_BLOCK_FWGB_FILE_LIST);
   if(!file_exists(fileName)){
      //printf("compileGeneric 第二次编译的文件不存在 %s\n",fileName);
      return NULL;
   }

   char functable[512];
   sprintf(functable,"%s/%s",objectRootPath,AET_SUPER_CALL_FILE_LIST);
   bool havefunctable = file_exists(functable);

   char fileList[1024*10];
   fileList[0]='\0';//必须加否则buffer内存不可知
   readFile(fileName,fileList,1024*10);

   char *cFiles[100];
   char *compileFiles[100];
   int compileFileCount= gsplit (fileList,"\n",cFiles,100);
   struct command *commands;  /* each command buffer with above info.  */
   commands = (struct command *) alloca (compileFileCount * sizeof (struct command));
   int n_commands =0;      /* # of command.  */
   int i;
   for(i=0;i<compileFileCount;i++){
      char *fileName=cFiles[i];
      //有逗号说明要编译的文件由源文件来编，逗号来自middlefile.c的方法 createCompileUnitFile
      if(strstr(fileName,",")){
         char *items[3];
         int length= gsplit (fileName,",",items,3);
         //0 泛型块文件的文件名 1 源文件 2 源文件对应的输出o文件
         gcc_assert(length==3);
         if(!needSecondCompile(items[1],items[2])){
            printf("不需要编译泛型文件:%s\n",items[1]);
            continue;
         }
         int ret=remove((const char *)items[2]); //移走源文件的输出o文件
         char *params = getParams(items[2]);
         printf("compileGeneric 00 第二次编译的泛型文件:\n1.源文件:%s\n2.依赖的泛型块文件:\
               %s\n3.输出文件:%s\n4.移走.o文件ok:%d\n5.编译参数据：%s\n",
               items[1],items[0],items[2],ret,params);
         char dcl[512];//注意0代表是泛型 1代表supercall
         if(havefunctable)
            sprintf(dcl,"-Dnclcompilefile0%s,%s",items[0],functable);
         else
            sprintf(dcl,"-Dnclcompilefile0%s",items[0]);
         createSecondCompileParms (dcl,items[1],params,commands,n_commands);
         compileFiles[n_commands]=items[1];
         n_commands++;
         free(params);
      }
   }
   secondCompile(gcc,commands,n_commands,compileFiles,0);
}

static void compileSupercall(char *gcc,char *objectRootPath)
{
   char fileName[512];
   sprintf(fileName,"%s/%s",objectRootPath,AET_SUPER_CALL_FILE_LIST);
   if(!file_exists(fileName)){
      return;
   }
   char buffer[1024*100];
   buffer[0]='\0';//必须加否则buffer内存不可知
   readFile(fileName,buffer,1024*100);
   char *functable = strstr(buffer,SEPARATION);
   int len =strlen(buffer)-strlen(functable);
   if(len==0) //没有二次编译的supercall文件
      return;
   char *files = xstrndup(buffer,len);

   char *cFiles[100];
   char *fileList[100];
   int compileFileCount= gsplit (files,"\n",fileList,100);
   struct command *commands;  /* each command buffer with above info.  */
   commands = (struct command *) alloca (compileFileCount * sizeof (struct command));
   int n_commands =0;      /* # of command.  */
   int i;
   for(i=0;i<compileFileCount;i++){
      //有逗号说明要编译的文件由源文件来编，逗号来自middlefile.c的方法 createCompileUnitFile
      char *f=strstr(fileList[i],",");
      int flen=strlen(fileList[i])-strlen(f);
      char *cf = xstrndup(fileList[i],flen);
      char *of = f+1;//跳过逗号
      if(!needSecondCompile(cf,of)){
         printf("不需要编译supercall文件:%s\n",cf);
         continue;
      }
      remove(of); //移走源文件的输出o文件
      char *params = getParams(of);
      printf("compileSupercall 00 第二次编译:\n1.源文件:%s\n 2.输出文件:%s\n 编译参数据：%s\n",cf,of,params);
      char dcl[512];//注意0代表是泛型 1代表supercall
      sprintf(dcl,"-Dnclcompilefile1%s",fileName);
      createSecondCompileParms (dcl,cf,params,commands,n_commands);
      cFiles[n_commands] = cf;
      n_commands++;
      free(params);
   }
   secondCompile(gcc,commands,n_commands,cFiles,1);
}

/**
 * 编译链接函数所在的文件,返回.o对象文件
 * 注意这里的源文件 AET_MTCS_LINK_FILE_LIST_NAME 后缀是.o
 * 所以编译时要改回.c文件，cfile 是从.o改为.c的文件
 */
static char *compileLinkLibDevice(char *gcc,char *objectRootPath)
{
   //与mtcs_link_link生成的相同
   char compileFileName[255];
   sprintf(compileFileName,"%s/%s",objectRootPath,AET_MTCS_LINK_FILE_LIST_NAME);

   char src[512];
   sprintf(src,"%s",compileFileName);
   if(!file_exists(src))
      return NULL;
   char dest[255];
   sprintf(dest,"%s.o",compileFileName);
   if(file_exists(dest)){
      unsigned long long otime= getLastModified(dest);
      unsigned long long stime= getLastModified(src);
      printf("最后的.o文件的修改时间大于等于源文件%s,不需要编译。last:%llu ofile:%llu\n",
                     AET_MTCS_LINK_FILE_LIST_NAME,stime,otime);
      if(otime>stime)
         return xstrdup(dest);
   }

   char cfile[255];
   sprintf(cfile,"%s",compileFileName);
   int len=strlen(cfile);
   cfile[len-1]='c';
   int ret=rename(src,cfile);
   if(ret!=0){
      printf("出错 rename :%s %s\n",src,cfile);
   }
   char *objectFile= compileSingleFile(gcc,objectRootPath,cfile,dest,NULL,0);
   ret=rename(cfile,src);
   if(ret!=0){
      printf("出错 rename :%s %s\n",src,cfile);
   }
   if(objectFile)
      return xstrdup(objectFile);
   return NULL;
}

/**
 * 加新的.o到最终目标
 * 两类文件的.o要加入到链结器中。
 * 1.temp_func_track_45.c 生成的.o文件
 * 2.接口的实现文件。
 */
static char **createNewArgv(char **ld_argv,char *middleFileObj,char *mtcsLinkObj,
      char *noteAet,int usemtcs)
{
    int argc= getArgc(ld_argv);
    int total=argc;
    int i;
    if(middleFileObj!=NULL)
        total+=1;
    if(mtcsLinkObj!=NULL)
        total+=1;
    char *appAetLibs[10];
    int appAetLibCount=createAetLib(appAetLibs,ld_argv,argc,usemtcs);
    total+=appAetLibCount;
    if(noteAet!=NULL)
       total+=1;//加入noteAet;
    total+=1;//放NULL

    char **real_argv = XCNEWVEC (char *, total);
    const char ** argv = CONST_CAST2 (const char **, char **,real_argv);
    int count=0;
    for(i=0;i<argc;i++)
      argv[count++]=ld_argv[i];
    if(middleFileObj)
      argv[count++]=middleFileObj;
    if(mtcsLinkObj)
      argv[count++]=mtcsLinkObj;
    //加入缺省的库libaet.so和libaet_cudao.so
    for(i=0;i<appAetLibCount;i++)
       argv[count++]=appAetLibs[i];
    if(noteAet)
       argv[count++]=noteAet;
    argv[count++]=(char*)0;
    return argv;
}

/**
 * 目标文件是不是so文件
 */
static int isSoOrStaticTarget()
{
   char *p = getenv ("COLLECT_GCC_OPTIONS");
   if(!p)
      return 0;
   if(strstr(p,"-shared")){
      return 1;
   }
   if(strstr(p,"--static")){
      return 2;
   }
   return 0;
}


/* callback data */
typedef struct
{
   int fd;
   char *content;
} AetCallbackData;


/* 读取 .aetprog section */
static int read_aetprog_section_cb (void *data, const char *name,off_t offset, off_t length)
{
   const char *noteName = ".aetprog";
   AetCallbackData *cb_data = (AetCallbackData *) data;

   if (strcmp (name, noteName) != 0)
      return 1;
   if (length <= 0)
      return 0;
   char *buf = (char *) xmalloc (length + 1);
   if (!buf)
      return 0;
   buf[length] = '\0';
   if (lseek (cb_data->fd, offset, SEEK_SET) < 0  || read (cb_data->fd, buf, length) != length){
       free (buf);
       return 0;
   }

   /* 如果之前已经有内容，先释放 */
   cb_data->content = buf;
   return 0;
}


/* 读取 .aetprog section */
static char *extract_aetprog_section (const char *obj_file_path)
{
   const char *errmsg;
   int err;
   int fd;
   simple_object_read *sobj;
   AetCallbackData cb_data;
   fd = open (obj_file_path, O_RDONLY | O_BINARY);
   if (fd < 0)
      return NULL;

   sobj = simple_object_start_read (fd, 0, "gcc", &errmsg, &err);
   if (!sobj){
      close (fd);
      return NULL;
   }

   cb_data.fd = fd;
   cb_data.content = NULL;
   simple_object_find_sections (sobj, read_aetprog_section_cb, &cb_data,&err);
   simple_object_release_read (sobj);
   close (fd);
   return cb_data.content;
}


static char *get_full_path (const char *name)
{
   struct stat st;
   char *path;
   char *p;
   if (stat (name, &st) != 0)
      return NULL;

   path = realpath (name, NULL);
   if (path == NULL)
      return NULL;

   if (S_ISDIR (st.st_mode))
      return path;

   if (S_ISREG (st.st_mode)){
      p = strrchr (path, '/');
      if (p){
         /* 根目录下的文件 */
         if (p == path)
            p[1] = '\0';
         else
            *p = '\0';
      }
      return path;
   }
   free (path);
   return NULL;
}

//gcc test.c -o test
//这样编译 ofile = /temp/cccZ0Yfv.o
//aetprogOfile = test.o 并不存在，但collect.o是与test.o为前繈名保存在当前路径的
//一般两个文件名是相同的
static char *getCollectFile(char *ofile,char *aetprogOfile)
{
   char collectName[256];
   sprintf(collectName,"%s.collect.o",ofile);//来自middlefile.c中的saveFile
   if(file_exists(collectName)){
      return xstrdup(collectName);
   }
   sprintf(collectName,"%s.collect.o",aetprogOfile);//来自middlefile.c中的saveFile
   if(file_exists(collectName)){
      return xstrdup(collectName);
   }
   return NULL;
}

/**
 * o文件的aetprog section内容
 * 格式:cfile+","+ofile+","+useMtcs+","+sysName+","+...
 */
static AetProgData *readAetProg(char *file,char **aetprogContent)
{
   char *aetprog = extract_aetprog_section(file);
   //不是aet相关的文件
   if(!aetprog){
      return NULL;
   }
   char *temp = xstrdup(aetprog);
   AetProgData *data = create_aet_prog(aetprog);
   if(data!=NULL){
      *aetprogContent = temp;
   }else{
      free(temp);
   }
   return data;
}

static char *createObjectRootPath(char *ofile)
{
   //取第一个.o的路径作为对象路径。
   //不能用/temp目录否则在编译中间文件temp_func_track_45时报错：
   // Assembler messages:
   //错误： can't open /tmp/xxx.s for reading: 没有那个文件或目录
   char *path = get_full_path(ofile);
   if(!path){
      //取当前路径
      char cwd[PATH_MAX];
      if (getcwd(cwd, sizeof(cwd)) != NULL){
          path = xstrdup(cwd);
      }else
         fatal_error (UNKNOWN_LOCATION, "取文件的路径失败:%qs",ofile);
   }
   if(!endswith(path,"/")){
      char temp[256];
      sprintf(temp,"%s/",path);
      char *ret = xstrdup(temp);
      free(path);
      return ret;
   }else{
      return path;
   }
}

/**
 * 被collect2.c的do_link调用
 * 判断是不是编译aet
 * 写入库信息到文件
 * 编译类方法检查
 * 第二次编译泛型相关的文件
 * 在原链接参数中加入新编译的.o文件。
 */
char **aet_collect(const char *prog,char **ld_argv,const char *atsuffix)
{
   //printLdArgv(ld_argv,"之前");
   int count=0;
   int i=0;
   char *buffer=xmalloc(1024*256);
   buffer[0]='\0';
   char *aetprogContent=xmalloc(1024*1024);
   aetprogContent[0]='\0';
   unsigned long long maxtime = 0;
   char *objectRootPath = NULL;
   bool useMtcs = false;
   //第个.o文件是否有对应的collect文件。如果有加入到buffer,buffer作为源代码加入到temp_func_track_45.c中
   //并在middlefile.c中处理
   nuint64 time =gettime();
   int ofs=0;
   while(ld_argv[i]!=(char*)0){
      char *arg=ld_argv[i];
      if(endswith(arg,".o")){
         ofs++;
         char *aetprog = NULL;
         AetProgData *data = readAetProg(arg,&aetprog);
         if(data){
            //说明是aet相关文件
            strcat(aetprogContent,aetprog);
            strcat(aetprogContent,"\n");
            unsigned long long lasttime =  getLastModified(arg);
            if(lasttime>maxtime)
               maxtime = lasttime;
            if(!objectRootPath){
               objectRootPath = createObjectRootPath(data->ofile);
            }
            if(data->useMtcs)
               useMtcs = true;
            //收集编译信息的文件,比如二次编译泛型
            char *collectFile = getCollectFile(arg,data->ofile);
            if(collectFile!=NULL){
               strcat(buffer,collectFile);
               strcat(buffer,"\n");
               free(collectFile);
               count++;
            }
            free_aet_prog(data);
            free(aetprog);
         }
      }
      i++;
   }
   nuint64 time1 =gettime();
   printf("读文件所时间(ms):%llu 文件个数：%d ofile:%d count:%d\n",time1-time,i,ofs,count);
   if(strlen(aetprogContent)>0){
      int target = isSoOrStaticTarget();
      char *gcc=c_file_name;
      //1.编译temp_func_track_45.c
      char *middleObj = compileMiddleFile (gcc,objectRootPath,aetprogContent,buffer,target,maxtime);
      char *mtcsLinkObj=NULL;
      if (count > 0){
         //2.生成所需要的库文件
         collectUseLibFile(prog,ld_argv, atsuffix,objectRootPath,useMtcs);
         //3.泛型块和fwgb
         compileGeneric(gcc,objectRootPath);
         //4.编译调用 super的文件
         compileSupercall(gcc,objectRootPath);
         //5.编译mtcslink
         mtcsLinkObj=compileLinkLibDevice(gcc,objectRootPath);
      }
      //6.编译生成section的新内容
      char *noteAet=compileNote(gcc,objectRootPath);
      //最后一步是生成新的链接参数列表。
      char **aetargv=createNewArgv(ld_argv,middleObj,mtcsLinkObj,noteAet,useMtcs);
      //把 temp_func_track_45.o改成最新的。下次make，如果没改变.o的时间就不用再编译了
      if(file_exists(middleObj)){
         utime(middleObj,NULL);
      }
      free(buffer);
      //printLdArgv(aetargv,"之后--");
      return aetargv;
   }
   free(buffer);
   //printLdArgv(ld_argv,"之后");
   return ld_argv;
}
