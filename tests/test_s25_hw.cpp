#include "rottr/x64_bridge.h"
#include "rottr/win32_host.h"
#include <cstdio>
namespace { bool expect(bool c,const char*m){if(!c)std::fprintf(stderr,"FAIL: %s\n",m);return c;} }
int main(){
  rottr::ensureHostModulesRegistered();
  if(!expect(rottr::resolveHostExport("hid.dll","HidD_GetHidGuid",0,false)!=0,"HidD_GetHidGuid")) return 1;
  if(!expect(rottr::resolveHostExport("msacm32.dll","acmStreamOpen",0,false)!=0,"acmStreamOpen")) return 1;
  if(!expect(rottr::resolveHostExport("winmm.dll","joyGetNumDevs",0,false)!=0,"joyGetNumDevs")) return 1;
  if(!expect(rottr::resolveHostExport("iphlpapi.dll","GetAdaptersAddresses",0,false)!=0,"GetAdaptersAddresses")) return 1;
  if(!expect(rottr::resolveHostExport("winmm.dll","timeGetDevCaps",0,false)!=0,"timeGetDevCaps")) return 1;
  std::puts("OK"); return 0;
}
