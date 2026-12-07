#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include "game_version.hpp"
#include <cstdio>
#include <string>
#include <cstdint>
#include <cwchar>

namespace {
struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { if(value && value!=INVALID_HANDLE_VALUE) CloseHandle(value); }
    operator HANDLE() const { return value; }
};
bool find_module(DWORD pid,const wchar_t* name,std::uintptr_t& address,std::wstring* path=nullptr) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,pid));
    if(snapshot.value==INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W module{}; module.dwSize=sizeof(module);
    if(Module32FirstW(snapshot,&module)) do {
        if(_wcsicmp(module.szModule,name)==0) {
            address=reinterpret_cast<std::uintptr_t>(module.modBaseAddr);
            if(path) *path=module.szExePath;
            return true;
        }
    } while(Module32NextW(snapshot,&module));
    return false;
}
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    DWORD pid=0;
    {
        Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
        PROCESSENTRY32W entry{}; entry.dwSize=sizeof(entry);
        if(Process32FirstW(snapshot,&entry)) do {
            if(_wcsicmp(entry.szExeFile,L"DarkSoulsII.exe")==0) {
                if(pid) { std::puts("Найдено несколько процессов SotFS. Оставьте одну игру."); return 1; }
                pid=entry.th32ProcessID;
            }
        } while(Process32NextW(snapshot,&entry));
    }
    if(!pid) { std::puts("Откройте SotFS, загрузите персонажа и запустите загрузчик снова."); return 1; }
    Handle process(OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_CREATE_THREAD|PROCESS_VM_READ|PROCESS_VM_WRITE|PROCESS_VM_OPERATION,FALSE,pid));
    if(!process.value) { std::printf("Не удалось открыть процесс игры: %lu\n",GetLastError()); return 2; }
    wchar_t executable[32768]{}; DWORD size=32768;
    if(!QueryFullProcessImageNameW(process,0,executable,&size) || ds2build::runtime::hash_file(executable)!=ds2build::runtime::SupportedGameHash) {
        std::puts("Версия EXE не поддерживается. Изменений памяти не сделано."); return 3;
    }
    std::wstring folder=executable; folder.resize(folder.find_last_of(L'\\')+1);
    if(GetPrivateProfileIntW(L"online",L"blockNetworkAccess",0,(folder+L"modengine.ini").c_str())!=1) {
        std::puts("Для тестовой сборки нужен Mod Engine с blockNetworkAccess=1."); return 4;
    }
    std::uintptr_t module_address=0;
    if(find_module(pid,L"BuildSwap.dll",module_address)) {
        std::puts("BuildSwap уже подключён. Новую сборку можно подключить после перезапуска игры."); return 0;
    }
    std::wstring engine_path;
    if(!find_module(pid,L"dinput8.dll",module_address,&engine_path) ||
       _wcsicmp(engine_path.c_str(),(folder+L"dinput8.dll").c_str())!=0) {
        std::puts("Ожидаемый загрузчик офлайн Mod Engine не загружен в игре."); return 5;
    }
    wchar_t dll[32768]{};
    DWORD length=GetModuleFileNameW(nullptr,dll,32768);
    wchar_t* slash=wcsrchr(dll,L'\\');
    if(!length || length>=32768 || !slash || (slash-dll)>32730) return 6;
    wcscpy(slash+1,L"BuildSwap.dll");
    if(GetFileAttributesW(dll)==INVALID_FILE_ATTRIBUTES) {
        std::puts("Рядом с загрузчиком нет BuildSwap.dll."); return 6;
    }
    auto local_load=GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"LoadLibraryW");
    HMODULE owner=nullptr;
    if(!local_load || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(local_load),&owner)) return 7;
    wchar_t owner_path[32768]{};
    GetModuleFileNameW(owner,owner_path,32768);
    const wchar_t* owner_name=wcsrchr(owner_path,L'\\');
    std::uintptr_t remote_owner=0;
    if(!owner_name || !find_module(pid,owner_name+1,remote_owner)) return 7;
    auto remote_load=reinterpret_cast<LPTHREAD_START_ROUTINE>(remote_owner+
        reinterpret_cast<std::uintptr_t>(local_load)-reinterpret_cast<std::uintptr_t>(owner));
    SIZE_T bytes=(wcslen(dll)+1)*sizeof(wchar_t);
    void* remote=VirtualAllocEx(process,nullptr,bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    SIZE_T written=0;
    if(!remote || !WriteProcessMemory(process,remote,dll,bytes,&written) || written!=bytes) {
        if(remote) VirtualFreeEx(process,remote,0,MEM_RELEASE);
        std::puts("Не удалось передать путь DLL в игру."); return 8;
    }
    Handle thread(CreateRemoteThread(process,nullptr,0,remote_load,remote,0,nullptr));
    if(!thread.value) { VirtualFreeEx(process,remote,0,MEM_RELEASE); return 9; }
    DWORD wait=WaitForSingleObject(thread,15000);
    if(wait==WAIT_OBJECT_0) VirtualFreeEx(process,remote,0,MEM_RELEASE);
    if(wait!=WAIT_OBJECT_0) { std::puts("Загрузка DLL ещё не завершилась. Не повторяйте подключение до проверки лога."); return 10; }
    if(!find_module(pid,L"BuildSwap.dll",module_address)) {
        std::puts("Windows не загрузила DLL. Проверьте BuildSwap.log."); return 11;
    }
    std::puts("BuildSwap подключён. Результат инициализации записывается в BuildSwap.log.");
    return 0;
}
