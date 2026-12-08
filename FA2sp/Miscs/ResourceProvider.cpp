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
#include <unordered_set>
#include <climits>
namespace {
using Bytes=std::vector<unsigned char>;
std::wstring Wide(const std::string& s){int n=MultiByteToWideChar(CP_ACP,0,s.data(),int(s.size()),nullptr,0);std::wstring w(n,0);if(n)MultiByteToWideChar(CP_ACP,0,s.data(),int(s.size()),w.data(),n);return w;}
std::string Utf8(const std::wstring& w){int n=WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),nullptr,0,nullptr,nullptr);std::string s(n,0);if(n)WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),s.data(),n,nullptr,nullptr);return s;}
bool Candidate(const unsigned char* p){return !memcmp(p,"PK\3\4",4)||!memcmp(p,"KHPK",4);}

// The editor end is asynchronous; the service keeps its inherited synchronous
// handles and the same wire format. This avoids a scheduler tick per query.
bool CreateProviderPipe(HANDLE& editor, HANDLE& service, bool editorWrites)
{
 static LONG sequence = 0;
 wchar_t name[128]{};
 swprintf_s(name, L"\\\\.\\pipe\\FA2sp-Resource-%lu-%lu-%ld", GetCurrentProcessId(),
     GetTickCount(), InterlockedIncrement(&sequence));
 const DWORD direction = editorWrites ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND;
 editor = CreateNamedPipeW(name, direction | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, nullptr);
 if (editor == INVALID_HANDLE_VALUE) {
  editor = nullptr;
  return false;
 }

 SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
 service = CreateFileW(name, editorWrites ? GENERIC_READ : GENERIC_WRITE,
     0, &inherit, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
 if (service != INVALID_HANDLE_VALUE) return true;
 service = nullptr;
 return false;
}

struct Provider {
 HANDLE Input=nullptr,Output=nullptr,Process=nullptr,Job=nullptr,IoEvent=nullptr;
 std::string Root;size_t Count=SIZE_MAX;bool Extended=false,Failed=false;
 bool HasPackages=true;
 unsigned RequestOperation=0;
 const char* FailureStep="startup";
 DWORD IoError=0;
 ResourceWire::Response LastResponse{};
 std::unordered_set<std::string> MissingNames;
 ~Provider(){Stop();}
 void Stop(){for(auto* h:{&Input,&Output,&Job,&Process,&IoEvent}){if(*h)CloseHandle(*h);*h=nullptr;}Count=SIZE_MAX;MissingNames.clear();}
 bool Start(){
  if(Process)return true;if(Failed)return false;
  RequestOperation=0;
  FailureStep="startup";
  IoError=0;
  LastResponse={};
  wchar_t module[MAX_PATH]{};GetModuleFileNameW(nullptr,module,MAX_PATH);
  auto exe=std::filesystem::path(module).parent_path()/L"Kaleidoscope.Resource.Service.exe";
  if(GetFileAttributesW(exe.c_str())==INVALID_FILE_ATTRIBUTES){
   Logger::Info("[ResourceProvider] Service EXE unavailable; using native lookup.\n");
   Failed=true;return false;
  }
  HANDLE inRead=nullptr,outWrite=nullptr;
  IoEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
  if(!IoEvent||!CreateProviderPipe(Input,inRead,true)||!CreateProviderPipe(Output,outWrite,false)){
   if(inRead)CloseHandle(inRead);if(outWrite)CloseHandle(outWrite);
   throw std::runtime_error("resource-provider-pipe");
  }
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
  if(!launched)throw std::runtime_error("resource-provider-launch");
  Process=pi.hProcess;
  if(!AssignProcessToJobObject(Job,Process)){TerminateProcess(Process,1);CloseHandle(pi.hThread);throw std::runtime_error("resource-provider-job");}
  ResumeThread(pi.hThread);CloseHandle(pi.hThread);return true;
 }
 bool Transfer(HANDLE pipe, void* data, size_t count, bool write, ULONGLONG deadline)
 {
  auto* bytes = static_cast<unsigned char*>(data);
  while(count) {
   if(GetTickCount64() >= deadline){IoError=ERROR_TIMEOUT;return false;}
   if(!ResetEvent(IoEvent)){IoError=GetLastError();return false;}
   OVERLAPPED io{};
   io.hEvent = IoEvent;
   const DWORD size = static_cast<DWORD>((std::min)(count, size_t(1024*1024)));
   DWORD transferred = 0;
   const BOOL complete = write ? WriteFile(pipe, bytes, size, &transferred, &io)
       : ReadFile(pipe, bytes, size, &transferred, &io);
   if(!complete) {
    const DWORD error=GetLastError();
    if(error != ERROR_IO_PENDING){IoError=error;return false;}
    const auto now = GetTickCount64();
    const auto wait=WaitForSingleObject(IoEvent, now < deadline ? static_cast<DWORD>(deadline-now) : 0);
    if(wait != WAIT_OBJECT_0) {
     IoError=wait==WAIT_TIMEOUT?ERROR_TIMEOUT:GetLastError();
     CancelIoEx(pipe, &io);
     GetOverlappedResult(pipe, &io, &transferred, TRUE);
     return false;
    }
    if(!GetOverlappedResult(pipe, &io, &transferred, FALSE)){IoError=GetLastError();return false;}
   }
   if(!transferred){IoError=ERROR_HANDLE_EOF;return false;}
   bytes += transferred;
   count -= transferred;
  }
  return true;
 }
 ResourceWire::Response Request(unsigned op,const Bytes& b,Bytes& result)
 {
  RequestOperation=op;
  LastResponse={};
  IoError=0;
  ResourceWire::Request request{ResourceWire::Magic,op,unsigned(b.size())};
  const auto deadline=GetTickCount64()+30000;
  FailureStep="send";
  if(b.size()>INT_MAX || !Transfer(Input,&request,sizeof(request),true,deadline) ||
      !Transfer(Input,const_cast<unsigned char*>(b.data()),b.size(),true,deadline))
   throw std::runtime_error("resource-provider-send");
  FailureStep="response-header";
  if(!Transfer(Output,&LastResponse,sizeof(LastResponse),false,deadline))
   throw std::runtime_error("resource-provider-header");
  FailureStep="response-format";
  if(LastResponse.Magic!=ResourceWire::Magic || LastResponse.Status>ResourceWire::Invalid || LastResponse.Bytes>INT_MAX)
   throw std::runtime_error("resource-provider-format");
  FailureStep="response-body";
  result.resize(size_t(LastResponse.Bytes));
  if(!Transfer(Output,result.data(),result.size(),false,deadline))
   throw std::runtime_error("resource-provider-body");
  return LastResponse;
 }
 ResourceWire::Response Command(unsigned op,const Bytes& b){Bytes out;auto r=Request(op,b,out);FailureStep="command-status";if(r.Status!=ResourceWire::Found||!out.empty())throw std::runtime_error("resource-provider-command");return r;}
 bool Sync(){
  const std::string root=CFinalSunApp::FilePath();const bool ext=ExtConfigs::ExtMixLoader;
  const auto& archives=MixLoader::Instance().ResourceArchives();const size_t count=ext?archives.size():CMixFile::ArraySize();
  if(root==Root&&count==Count&&ext==Extended)return HasPackages;
  MissingNames.clear();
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
  const auto mounts=Command(ResourceWire::FinishMounts,{});
  // Older services leave Flags clear, so keep probing unless they report an empty snapshot.
  HasPackages=(mounts.Flags&ResourceWire::NoMountedPackages)==0;
  Root=root;Count=count;Extended=ext;
  // FA2sp's FString formatter supports %u, but not the printf %lu modifier.
  // Keep diagnostic formatting consistent with the editor logger.
  Logger::Info("[ResourceProvider] %s: protocol=1 transport=overlapped service-pid=%u decoded-archives=%u.\n",
      HasPackages?"Ready":"No packages mounted; using native lookup",unsigned(GetProcessId(Process)),unsigned(count));
  return HasPackages;
 }
};
Provider State;std::mutex Mutex;
}
ResourceProvider::Result ResourceProvider::Lookup(const char* name,bool read,Bytes& output){
 std::lock_guard<std::mutex> lock(Mutex);output.clear();
 if(!name||strchr(name,':')||strchr(name,'/')||strchr(name,'\\'))return Result::Missing;
 try {
  if(!State.Start()||!State.Sync())return Result::Missing;
  auto normalized=Utf8(Wide(name));
  for(char& c:normalized)if(c>='A'&&c<='Z')c+=('a'-'A');
  if(State.MissingNames.contains(normalized))return Result::Missing;
  const Bytes request(normalized.begin(),normalized.end());
  const auto response=State.Request(read?ResourceWire::Read:ResourceWire::Probe,request,output);
  if(response.Status==ResourceWire::Found)return Result::Found;
  if(response.Status==ResourceWire::Invalid)return Result::Invalid;
  if(State.MissingNames.size()<32768)State.MissingNames.insert(std::move(normalized));
  return Result::Missing;
 }
 catch(...){
  const DWORD pid=State.Process?GetProcessId(State.Process):0;
  Logger::Warn("[ResourceProvider] Disabled: service-pid=%u op=%u stage=%s win32=%u magic-valid=%u status=%u.\n",
      unsigned(pid),State.RequestOperation,State.FailureStep,unsigned(State.IoError),
      unsigned(State.LastResponse.Magic==ResourceWire::Magic),State.LastResponse.Status);
  State.Stop();State.Failed=true;
  return Result::Missing;
 }
}
void ResourceProvider::Reset(){std::lock_guard<std::mutex> lock(Mutex);State.Stop();State.Root.clear();State.Failed=false;}
