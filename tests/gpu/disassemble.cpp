#include <windows.h>
#include <stdio.h>
#include <d3dcommon.h>
typedef HRESULT(WINAPI*F)(LPCVOID,SIZE_T,UINT,LPCSTR,ID3DBlob**);
int main(int c,char**v){HMODULE m=LoadLibraryA("d3dcompiler_46.dll");if(!m)m=LoadLibraryA("d3dcompiler_47.dll");F f=(F)GetProcAddress(m,"D3DDisassemble");printf("%p %p\n",m,f);
 for(int i=1;i<c;i++){FILE*x=fopen(v[i],"rb");fseek(x,0,2);long n=ftell(x);rewind(x);char*b=(char*)malloc(n);fread(b,1,n,x);fclose(x);ID3DBlob*o=0;HRESULT h=f(b,n,0,0,&o);printf("%s %lx\n",v[i],h);if(h==0){char p[300];sprintf(p,"%s.asm",v[i]);x=fopen(p,"wb");fwrite(o->GetBufferPointer(),1,o->GetBufferSize(),x);fclose(x);o->Release();}free(b);}return 0;}
