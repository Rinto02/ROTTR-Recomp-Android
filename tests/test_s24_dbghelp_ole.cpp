#include "rottr/x64_bridge.h"
#include "rottr/win32_host.h"
#include <cstdio>
namespace { bool expect(bool c,const char*m){if(!c)std::fprintf(stderr,"FAIL: %s\n",m);return c;} }
int main(){
  rottr::ensureHostModulesRegistered();
  const char* dbg[]={"SymCleanup","SymFromAddr","SymGetLineFromAddr64","SymSetOptions","SymGetModuleBase64"};
  for(const char*n:dbg) if(!expect(rottr::resolveHostExport("dbghelp.dll",n,0,false)!=0,n)) return 1;
  const char* ole[]={"CoCreateGuid","StringFromGUID2","CLSIDFromString","StringFromCLSID"};
  for(const char*n:ole) if(!expect(rottr::resolveHostExport("ole32.dll",n,0,false)!=0,n)) return 1;
  std::puts("OK"); return 0;
}
