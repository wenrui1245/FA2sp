#include "ResourceProvider.h"
#include "ResourceWire.h"
#include "../Ext/CLoading/Body.h"
#include "../FA2sp.h"
#include "../Logger.h"
#include <CFinalSunApp.h>
#include <CMixFile.h>
#include <Windows.h>
#include <filesystem>
#include <mutex>
#include <set>
#include <climits>
namespace {
using Bytes=std::vector<unsigned char>;
std::wstring Wide(const std::string& s){int n=MultiByteToWideChar(CP_ACP,0,s.data(),int(s.size()),nullptr,0);std::wstring w(n,0);if(n)MultiByteToWideChar(CP_ACP,0,s.data(),int(s.size()),w.data(),n);return w;}
std::string Utf8(const std::wstring& w){int n=WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),nullptr,0,nullptr,nullptr);std::string s(n,0);if(n)WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),s.data(),n,nullptr,nullptr);return s;}
bool Candidate(const unsigned char* p){return !memcmp(p,"PK\3\4",4)||!memcmp(p,"KHPK",4);}
struct Provider {
 HANDLE Input=nullptr,Output=nullptr,Process=nullptr,Job=nullptr;
 std::string Root;size_t Count=SIZE_MAX;bool Extended=false,Failed=false;
 ~Provider(){Stop();}
 void Stop(){for(auto* h:{&Input,&Output,&Job,&Process}){if(*h)CloseHandle(*h);*h=nullptr;}Count=SIZE_MAX;}
 bool Start(){
  if(Process)return true;if(Failed)return false;
  wchar_t module[MAX_PATH]{};GetModuleFileNameW(nullptr,module,MAX_PATH);
  auto exe=std::filesystem::path(module).parent_path()/L"Kaleidoscope.Resource.Service.exe";
  if(GetFileAttributesW(exe.c_str())==INVALID_FILE_ATTRIBUTES){Failed=true;return false;}
  SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};HANDLE inRead=nullptr,outWrite=nullptr;
  if(!CreatePipe(&inRead,&Input,&sa,0)||!CreatePipe(&Output,&outWrite,&sa,0)){if(inRead)CloseHandle(inRead);if(outWrite)CloseHandle(outWrite);Stop();Failed=true;return false;}
  SetHandleInformation(Input,HANDLE_FLAG_INHERIT,0);SetHandleInformation(Output,HANDLE_FLAG_INHERIT,0);
  SIZE_T bytes=0;InitializeProcThreadAttributeList(nullptr,1,0,&bytes);std::vector<unsigned char> attributes(bytes);
  auto* list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
  HANDLE handles[]{inRead,outWrite};const bool initialized=InitializeProcThreadAttributeList(list,1,0,&bytes)!=FALSE;bool ready=initialized;
  if(ready)ready=UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,handles,sizeof(handles),nullptr,nullptr)!=FALSE;
  STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput=inRead;si.StartupInfo.hStdOutput=outWrite;si.StartupInfo.hStdError=outWrite;si.lpAttributeList=list;
  PROCESS_INFORMATION pi{};std::wstring command=L"\""+exe.wstring()+L"\"";
  bool launched=false;
  if(ready){
   Job=CreateJobObjectW(nullptr,nullptr);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
   if(Job&&SetInformationJobObject(Job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))
    launched=CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW|CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT,nullptr,exe.parent_path().c_str(),&si.StartupInfo,&pi)!=FALSE;
  }
  if(initialized)DeleteProcThreadAttributeList(list);CloseHandle(inRead);CloseHandle(outWrite);
  if(!launched){Stop();Failed=true;return false;}
  Process=pi.hProcess;
  if(!AssignProcessToJobObject(Job,Process)){TerminateProcess(Process,1);CloseHandle(pi.hThread);Stop();Failed=true;return false;}
  ResumeThread(pi.hThread);CloseHandle(pi.hThread);return true;
 }
 bool Receive(void* data,size_t count){auto* p=static_cast<unsigned char*>(data);const auto start=GetTickCount64();while(count){DWORD available=0,got=0;
  if(!PeekNamedPipe(Output,nullptr,0,nullptr,&available,nullptr)||WaitForSingleObject(Process,0)==WAIT_OBJECT_0||GetTickCount64()-start>30000)return false;
  if(!available){Sleep(1);continue;}DWORD n=DWORD((std::min)(count,size_t(available)));if(!ReadFile(Output,p,n,&got,nullptr)||!got)return false;p+=got;count-=got;}return true;}
 bool Send(const void* data,size_t count){auto* p=static_cast<const unsigned char*>(data);while(count){DWORD done=0;DWORD n=DWORD((std::min)(count,size_t(1024*1024)));if(!WriteFile(Input,p,n,&done,nullptr)||!done)return false;p+=done;count-=done;}return true;}
 ResourceWire::Response Request(unsigned op,const Bytes& b,Bytes& result){ResourceWire::Response response{};ResourceWire::Request q{ResourceWire::Magic,op,unsigned(b.size())};
  if(b.size()>INT_MAX||!Send(&q,sizeof(q))||!Send(b.data(),b.size())||!Receive(&response,sizeof(response))||response.Magic!=ResourceWire::Magic||response.Status>ResourceWire::Invalid||response.Bytes>INT_MAX)throw std::runtime_error("resource-provider-transport");
  result.resize(size_t(response.Bytes));if(!Receive(result.data(),result.size()))throw std::runtime_error("resource-provider-response");return response;}
 void Command(unsigned op,const Bytes& b){Bytes out;auto r=Request(op,b,out);if(r.Status!=ResourceWire::Found||!out.empty())throw std::runtime_error("resource-provider-command");}
 bool Sync(){
  const std::string root=CFinalSunApp::FilePath();const bool ext=ExtConfigs::ExtMixLoader;
  const auto& archives=MixLoader::Instance().ResourceArchives();const size_t count=ext?archives.size():CMixFile::ArraySize();
  if(root==Root&&count==Count&&ext==Extended)return true;
  auto rootUtf8=Utf8(Wide(root));Command(ResourceWire::Reset,Bytes(rootUtf8.begin(),rootUtf8.end()));std::set<unsigned> seen;
  if(ext){for(const auto& mix:archives){FILE* f=nullptr;fopen_s(&f,mix.path.c_str(),"rb");if(!f)continue;std::unique_ptr<FILE,decltype(&fclose)> fileGuard(f,&fclose);
   for(const auto& entry:mix.entries){if(!seen.insert(entry.id).second||entry.size<22)continue;unsigned char prefix[8];
    if(_fseeki64(f,entry.offset,SEEK_SET)||fread(prefix,1,8,f)!=8||!Candidate(prefix))continue;
    ResourceWire::Range r{entry.offset,entry.size,entry.id};Bytes b(sizeof(r));memcpy(b.data(),&r,sizeof(r));const auto path=Utf8(Wide(mix.path));b.insert(b.end(),path.begin(),path.end());Command(ResourceWire::MountRange,b);
   }
  }}else{for(size_t i=0;i<count&&i<2000;++i){auto& mix=CMixFile::Array[i];for(int j=0;j<mix.get_c_files();++j){unsigned id=mix.get_id(j);if(!seen.insert(id).second)continue;
    const int size=mix.get_size(id);if(size<22)continue;Ccc_file file(false);if(file.open(id,mix))continue;unsigned char prefix[8]{};
    if(!file.read(prefix,8)&&Candidate(prefix)){Bytes b(size);file.seek(0);if(!file.read(b.data(),size))Command(ResourceWire::MountMemory,b);}file.close();
   }}}
  Command(ResourceWire::FinishMounts,{});Root=root;Count=count;Extended=ext;Logger::Info("[ResourceProvider] Ready: protocol=1 decoded-archives=%u.\n",unsigned(count));return true;
 }
};
Provider State;std::mutex Mutex;
}
ResourceProvider::Result ResourceProvider::Lookup(const char* name,bool read,Bytes& output){
 std::lock_guard<std::mutex> lock(Mutex);output.clear();
 if(!name||strchr(name,':')||strchr(name,'/')||strchr(name,'\\'))return Result::Missing;
 try{if(!State.Start()||!State.Sync())return Result::Missing;std::string n=Utf8(Wide(name));Bytes b(n.begin(),n.end());auto r=State.Request(read?ResourceWire::Read:ResourceWire::Probe,b,output);return r.Status==ResourceWire::Found?Result::Found:r.Status==ResourceWire::Invalid?Result::Invalid:Result::Missing;}
 catch(...){State.Stop();State.Failed=true;Logger::Warn("[ResourceProvider] Service failed or timed out; disabled for this editor session.\n");return Result::Missing;}
}
void ResourceProvider::Reset(){std::lock_guard<std::mutex> lock(Mutex);State.Stop();State.Root.clear();State.Failed=false;}
